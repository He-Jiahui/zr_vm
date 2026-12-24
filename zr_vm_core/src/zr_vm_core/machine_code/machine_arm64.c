/* AArch64 encoder for the platform IR (AAPCS64 and Apple calling conventions).
 *
 * x15-x17, d30 and d31 are never allocated.  Within a sequence x15 and x16 hold
 * operands, and x17 builds large offsets, so operands are loaded before x17 is
 * used for anything else.  x18 belongs to the platform and is never touched.
 * x29 holds the frame, sp is constant after the prologue. */
#include "machine_internal.h"

#define SP ((TZrByte)31u)
#define ZR ((TZrByte)31u)
#define X15 ((TZrByte)15u)
#define X16 ((TZrByte)16u)
#define X17 ((TZrByte)17u)
#define X29 ((TZrByte)29u)
#define D30 ((TZrByte)30u)
#define D31 ((TZrByte)31u)

enum { EQ = 0, NE = 1, HS = 2, LO = 3, MI = 4, VS = 6, HI = 8, LS = 9, GE = 10, LT = 11, GT = 12, LE = 13 };
enum { FIXUP_BRANCH26 = 0, FIXUP_BRANCH19 = 1, FIXUP_TABLE = 2 };

/* Above this many instructions a conditional branch may not reach its target. */
#define FAR_BRANCH_INSTRUCTIONS 4000u

typedef struct SZrArm64Mem {
    TZrByte base;
    TZrInt64 offset;
} SZrArm64Mem;

void zr_machine_arm64_registers(EZrMachineOs os, SZrMachineRegisterSet *registers) {
    ZR_UNUSED_PARAMETER(os);
    registers->callerSaved = 0x00007FFFu;       /* x0-x14 */
    registers->calleeSaved = 0x1FF80000u;       /* x19-x28 */
    registers->floatCallerSaved = 0x3FFF00FFu;  /* d0-d7, d16-d29 */
}

static TZrUInt32 here(const SZrMachineEmitter *e) {
    return (TZrUInt32)e->text->size;
}

static void emit(SZrMachineEmitter *e, TZrUInt32 word) {
    zr_machine_buffer_int(e->text, word, 4u);
}

static TZrBool is_wide(EZrMirType type) {
    return (TZrBool)(type == ZR_MIR_TYPE_I64 || type == ZR_MIR_TYPE_PTR);
}

static TZrUInt32 sf(EZrMirType type) {
    return is_wide(type) ? 0x80000000u : 0u;
}

/* Three-register form: rd = rn op rm. */
static void rrr(SZrMachineEmitter *e, TZrUInt32 op, TZrByte rd, TZrByte rn, TZrByte rm) {
    emit(e, op | (TZrUInt32)rm << 16 | (TZrUInt32)rn << 5 | rd);
}

static void rr(SZrMachineEmitter *e, TZrUInt32 op, TZrByte rd, TZrByte rn) {
    emit(e, op | (TZrUInt32)rn << 5 | rd);
}

static void move_reg(SZrMachineEmitter *e, TZrByte rd, TZrByte rn) {
    if (rd != rn) rrr(e, 0xAA0003E0u, rd, 0u, rn);
}

static void move_float(SZrMachineEmitter *e, TZrByte rd, TZrByte rn) {
    if (rd != rn) rr(e, 0x1E604000u, rd, rn);
}

/* Leaves the flags alone. */
static void load_immediate(SZrMachineEmitter *e, TZrByte rd, TZrUInt64 value) {
    TZrUInt32 zeros = 0u;
    TZrUInt32 ones = 0u;
    TZrUInt32 skip;
    TZrBool first = ZR_TRUE;
    for (TZrUInt32 i = 0u; i < 4u; ++i) {
        TZrUInt32 half = (TZrUInt32)(value >> (16u * i)) & 0xFFFFu;
        if (half == 0u) ++zeros;
        if (half == 0xFFFFu) ++ones;
    }
    skip = ones > zeros ? 0xFFFFu : 0u;
    for (TZrUInt32 i = 0u; i < 4u; ++i) {
        TZrUInt32 half = (TZrUInt32)(value >> (16u * i)) & 0xFFFFu;
        if (half == skip) continue;
        if (!first) emit(e, 0xF2800000u | i << 21 | half << 5 | rd);
        else if (skip != 0u) emit(e, 0x92800000u | i << 21 | (half ^ 0xFFFFu) << 5 | rd);
        else emit(e, 0xD2800000u | i << 21 | half << 5 | rd);
        first = ZR_FALSE;
    }
    if (first) emit(e, (skip != 0u ? 0x92800000u : 0xD2800000u) | rd);
}

/* rd = rn + offset with either register allowed to be sp; may use x17. */
static void add_offset(SZrMachineEmitter *e, TZrByte rd, TZrByte rn, TZrInt64 offset) {
    TZrUInt64 magnitude = offset < 0 ? (TZrUInt64)0 - (TZrUInt64)offset : (TZrUInt64)offset;
    TZrUInt32 op = offset < 0 ? 0xD1000000u : 0x91000000u;
    if (magnitude < (1u << 24)) {
        TZrUInt32 high = (TZrUInt32)(magnitude >> 12);
        TZrUInt32 low = (TZrUInt32)magnitude & 0xFFFu;
        if (high != 0u) {
            emit(e, op | 1u << 22 | high << 10 | (TZrUInt32)rn << 5 | rd);
            rn = rd;
        }
        if (low != 0u || (high == 0u && rd != rn)) emit(e, op | low << 10 | (TZrUInt32)rn << 5 | rd);
        return;
    }
    load_immediate(e, X17, (TZrUInt64)offset);
    rrr(e, 0x8B206000u, rd, rn, X17); /* extended register form accepts sp */
}

/* size is log2 of the access width; float selects a d register. */
static void memory(SZrMachineEmitter *e, TZrBool load, TZrBool isFloat, TZrUInt32 size, TZrByte rt, SZrArm64Mem mem) {
    TZrUInt32 op = 0x39000000u | size << 30 | (isFloat ? 1u << 26 : 0u) | (load ? 1u << 22 : 0u);
    if (mem.offset >= 0 && (mem.offset & ((1 << size) - 1)) == 0 && mem.offset >> size < 4096) {
        emit(e, op | (TZrUInt32)(mem.offset >> size) << 10 | (TZrUInt32)mem.base << 5 | rt);
    } else if (mem.offset >= -256 && mem.offset <= 255) {
        emit(e, (op & ~0x01000000u) | ((TZrUInt32)mem.offset & 0x1FFu) << 12 | (TZrUInt32)mem.base << 5 | rt);
    } else {
        load_immediate(e, X17, (TZrUInt64)mem.offset);
        rrr(e, 0x8B206000u, X17, mem.base, X17);
        emit(e, op | (TZrUInt32)X17 << 5 | rt);
    }
}

static SZrArm64Mem mem_at(TZrByte base, TZrInt64 offset) {
    SZrArm64Mem mem;
    mem.base = base;
    mem.offset = offset;
    return mem;
}

static SZrArm64Mem slot_mem(const SZrMachineEmitter *e, TZrUInt32 reg) {
    return mem_at(SP, (TZrInt64)e->frame.spillBase + 8 * (TZrInt64)e->allocation.locations[reg].slot);
}

static TZrUInt32 type_shift(EZrMirType type) {
    switch (type) {
        case ZR_MIR_TYPE_I1:
        case ZR_MIR_TYPE_I8: return 0u;
        case ZR_MIR_TYPE_I16: return 1u;
        case ZR_MIR_TYPE_I32: return 2u;
        default: return 3u;
    }
}

static void access_mem(SZrMachineEmitter *e, TZrBool load, TZrByte rt, SZrArm64Mem mem, EZrMirType type) {
    memory(e, load, (TZrBool)(type == ZR_MIR_TYPE_F64), type_shift(type), rt, mem);
}

static TZrByte held(const SZrMachineEmitter *e, const SZrMirOperand *operand) {
    return operand->kind == ZR_MIR_OPERAND_REG ? e->allocation.locations[operand->index].reg : ZR_MACHINE_NO_REGISTER;
}

static void load_int(SZrMachineEmitter *e, TZrByte reg, const SZrMirOperand *operand, EZrMirType type) {
    switch (operand->kind) {
        case ZR_MIR_OPERAND_REG:
            if (held(e, operand) == ZR_MACHINE_NO_REGISTER) {
                memory(e, ZR_TRUE, ZR_FALSE, 3u, reg, slot_mem(e, operand->index));
            } else {
                move_reg(e, reg, held(e, operand));
            }
            return;
        case ZR_MIR_OPERAND_IMM:
            load_immediate(e, reg, zr_mir_immediate(type, operand->imm));
            return;
        case ZR_MIR_OPERAND_SYMBOL:
            zr_machine_emit_relocation(e, ZR_MACHINE_RELOCATION_ARM64_PAGE21, here(e), operand->index, 0);
            emit(e, 0x90000000u | reg);
            zr_machine_emit_relocation(e, ZR_MACHINE_RELOCATION_ARM64_PAGEOFF12, here(e), operand->index, 0);
            rr(e, 0x91000000u, reg, reg);
            if (operand->imm != 0) add_offset(e, reg, reg, operand->imm);
            return;
        case ZR_MIR_OPERAND_FRAME:
            add_offset(e, reg, SP, (TZrInt64)e->frame.objectOffsets[operand->index] + operand->imm);
            return;
        default:
            zr_machine_emit_fail(e, ZR_MACHINE_INVALID_IR, "missing operand");
    }
}

static TZrByte int_reg(SZrMachineEmitter *e, const SZrMirOperand *operand, EZrMirType type, TZrByte scratch) {
    TZrByte reg = held(e, operand);
    if (reg != ZR_MACHINE_NO_REGISTER) return reg;
    load_int(e, scratch, operand, type);
    return scratch;
}

/* An F64 immediate goes through x17. */
static void load_float(SZrMachineEmitter *e, TZrByte reg, const SZrMirOperand *operand) {
    if (operand->kind == ZR_MIR_OPERAND_REG) {
        if (held(e, operand) == ZR_MACHINE_NO_REGISTER) {
            memory(e, ZR_TRUE, ZR_TRUE, 3u, reg, slot_mem(e, operand->index));
        } else {
            move_float(e, reg, held(e, operand));
        }
    } else if (operand->imm == 0) {
        emit(e, 0x2F00E400u | reg);
    } else {
        load_immediate(e, X17, (TZrUInt64)operand->imm);
        rr(e, 0x9E670000u, reg, X17);
    }
}

static TZrByte float_reg(SZrMachineEmitter *e, const SZrMirOperand *operand, TZrByte scratch) {
    TZrByte reg = held(e, operand);
    if (reg != ZR_MACHINE_NO_REGISTER) return reg;
    load_float(e, scratch, operand);
    return scratch;
}

static TZrByte result_reg(const SZrMachineEmitter *e, TZrUInt32 reg, TZrByte scratch) {
    TZrByte allocated = e->allocation.locations[reg].reg;
    return allocated != ZR_MACHINE_NO_REGISTER ? allocated : scratch;
}

static void store_int(SZrMachineEmitter *e, TZrUInt32 reg, TZrByte source) {
    if (e->allocation.locations[reg].reg != ZR_MACHINE_NO_REGISTER) {
        move_reg(e, e->allocation.locations[reg].reg, source);
    } else {
        memory(e, ZR_FALSE, ZR_FALSE, 3u, source, slot_mem(e, reg));
    }
}

static void store_float(SZrMachineEmitter *e, TZrUInt32 reg, TZrByte source) {
    if (e->allocation.locations[reg].reg != ZR_MACHINE_NO_REGISTER) {
        move_float(e, e->allocation.locations[reg].reg, source);
    } else {
        memory(e, ZR_FALSE, ZR_TRUE, 3u, source, slot_mem(e, reg));
    }
}

/* Clears the bits above a narrow type. */
static void normalize(SZrMachineEmitter *e, TZrByte rd, TZrByte rn, EZrMirType type) {
    switch (type) {
        case ZR_MIR_TYPE_I1: rr(e, 0x53000000u, rd, rn); return;
        case ZR_MIR_TYPE_I8: rr(e, 0x53001C00u, rd, rn); return;
        case ZR_MIR_TYPE_I16: rr(e, 0x53003C00u, rd, rn); return;
        case ZR_MIR_TYPE_I32: rrr(e, 0x2A0003E0u, rd, 0u, rn); return;
        default: move_reg(e, rd, rn); return;
    }
}

static TZrBool small_immediate(const SZrMirOperand *operand, EZrMirType type, TZrUInt32 *value) {
    TZrUInt64 bits;
    if (operand->kind != ZR_MIR_OPERAND_IMM) return ZR_FALSE;
    bits = zr_mir_immediate(type, operand->imm);
    *value = (TZrUInt32)bits;
    return (TZrBool)(bits < 4096u);
}

/* rd = a + b or a - b.  flags selects the flag-setting form, where rd may be ZR. */
static void add_sub(SZrMachineEmitter *e, TZrByte rd, const SZrMirOperand *a, const SZrMirOperand *b,
                    EZrMirType type, TZrBool subtract, TZrBool flags) {
    TZrUInt32 variant = sf(type) | (subtract ? 1u << 30 : 0u) | (flags ? 1u << 29 : 0u);
    TZrByte left = int_reg(e, a, type, X15);
    TZrUInt32 value;
    if (small_immediate(b, type, &value)) {
        emit(e, 0x11000000u | variant | value << 10 | (TZrUInt32)left << 5 | rd);
    } else {
        rrr(e, 0x0B000000u | variant, rd, left, int_reg(e, b, type, X16));
    }
}

static void emit_binary(SZrMachineEmitter *e, const SZrMirInstruction *ins, TZrUInt32 op) {
    TZrByte left = int_reg(e, &ins->a, ins->type, X15);
    TZrByte right = int_reg(e, &ins->b, ins->type, X16);
    TZrByte result = result_reg(e, ins->dst, X15);
    rrr(e, op | sf(ins->type), result, left, right);
    store_int(e, ins->dst, result);
}

static void emit_remainder(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrByte left = int_reg(e, &ins->a, ins->type, X15);
    TZrByte right = int_reg(e, &ins->b, ins->type, X16);
    TZrByte result = result_reg(e, ins->dst, X15);
    rrr(e, (ins->opcode == ZR_MIR_OP_SREM ? 0x1AC00C00u : 0x1AC00800u) | sf(ins->type), X17, left, right);
    /* msub result, x17, right, left */
    rrr(e, 0x1B008000u | sf(ins->type) | (TZrUInt32)left << 10, result, X17, right);
    store_int(e, ins->dst, result);
}

static void finish_condition(SZrMachineEmitter *e, TZrUInt32 reg, TZrUInt32 condition) {
    TZrByte result;
    if (zr_machine_folds_into_branch(e, e->instructionIndex, reg)) {
        e->pendingCompare = condition;
        return;
    }
    result = result_reg(e, reg, X15);
    emit(e, 0x1A9F07E0u | (condition ^ 1u) << 12 | result);
    store_int(e, reg, result);
}

static void emit_overflow(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrUInt32 condition = VS;
    switch (ins->opcode) {
        case ZR_MIR_OP_SADD_OVERFLOW: add_sub(e, X15, &ins->a, &ins->b, ins->type, ZR_FALSE, ZR_TRUE); break;
        case ZR_MIR_OP_SSUB_OVERFLOW: add_sub(e, X15, &ins->a, &ins->b, ins->type, ZR_TRUE, ZR_TRUE); break;
        case ZR_MIR_OP_UADD_OVERFLOW:
            add_sub(e, X15, &ins->a, &ins->b, ins->type, ZR_FALSE, ZR_TRUE);
            condition = HS;
            break;
        case ZR_MIR_OP_USUB_OVERFLOW:
            add_sub(e, X15, &ins->a, &ins->b, ins->type, ZR_TRUE, ZR_TRUE);
            condition = LO;
            break;
        default: {
            TZrBool isSigned = (TZrBool)(ins->opcode == ZR_MIR_OP_SMUL_OVERFLOW);
            TZrByte left = int_reg(e, &ins->a, ins->type, X15);
            TZrByte right = int_reg(e, &ins->b, ins->type, X16);
            rrr(e, isSigned ? 0x9B407C00u : 0x9BC07C00u, X17, left, right);
            rrr(e, 0x9B007C00u, X15, left, right);
            /* The high half must repeat the sign bit, or be zero when unsigned. */
            if (isSigned) emit(e, 0xEB80FC00u | (TZrUInt32)X15 << 16 | (TZrUInt32)X17 << 5 | ZR);
            else emit(e, 0xF1000000u | (TZrUInt32)X17 << 5 | ZR);
            condition = NE;
            break;
        }
    }
    store_int(e, ins->dst, X15); /* stores and moves keep the flags */
    finish_condition(e, ins->dst2, condition);
}

static TZrUInt32 predicate_condition(EZrMirPredicate predicate) {
    switch (predicate) {
        case ZR_MIR_EQ:
        case ZR_MIR_FEQ: return EQ;
        case ZR_MIR_NE:
        case ZR_MIR_FNE: return NE;
        case ZR_MIR_SLT: return LT;
        case ZR_MIR_SLE: return LE;
        case ZR_MIR_SGT:
        case ZR_MIR_FGT: return GT;
        case ZR_MIR_SGE:
        case ZR_MIR_FGE: return GE;
        case ZR_MIR_ULT: return LO;
        case ZR_MIR_ULE:
        case ZR_MIR_FLE: return LS;
        case ZR_MIR_UGT: return HI;
        case ZR_MIR_FLT: return MI;
        default: return HS;
    }
}

static void emit_select(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    if (ins->type == ZR_MIR_TYPE_F64) {
        TZrByte whenTrue = float_reg(e, &ins->b, D30);
        TZrByte whenFalse = float_reg(e, &ins->c, D31);
        TZrByte result = result_reg(e, ins->dst, D30);
        TZrByte condition = int_reg(e, &ins->a, ZR_MIR_TYPE_I1, X15);
        emit(e, 0x7100001Fu | (TZrUInt32)condition << 5);
        rrr(e, 0x1E600C00u | NE << 12, result, whenTrue, whenFalse);
        store_float(e, ins->dst, result);
    } else {
        TZrByte whenTrue = int_reg(e, &ins->b, ins->type, X15);
        TZrByte whenFalse = int_reg(e, &ins->c, ins->type, X16);
        TZrByte result = result_reg(e, ins->dst, X15);
        TZrByte condition = int_reg(e, &ins->a, ZR_MIR_TYPE_I1, X17);
        emit(e, 0x7100001Fu | (TZrUInt32)condition << 5);
        rrr(e, 0x9A800000u | NE << 12, result, whenTrue, whenFalse);
        store_int(e, ins->dst, result);
    }
}

static void emit_float_binary(SZrMachineEmitter *e, const SZrMirInstruction *ins, TZrUInt32 op) {
    TZrByte left = float_reg(e, &ins->a, D30);
    TZrByte right = float_reg(e, &ins->b, D31);
    TZrByte result = result_reg(e, ins->dst, D30);
    rrr(e, op, result, left, right);
    store_float(e, ins->dst, result);
}

static void emit_sign_extend(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrByte source = int_reg(e, &ins->a, ins->sourceType, X15);
    TZrByte result = result_reg(e, ins->dst, X15);
    TZrUInt32 width = ins->sourceType == ZR_MIR_TYPE_I1 ? 1u : 8u * zr_mir_type_size(ins->sourceType);
    rr(e, 0x93400000u | (width - 1u) << 10, result, source);
    if (!is_wide(ins->type)) normalize(e, result, result, ins->type);
    store_int(e, ins->dst, result);
}

static void emit_bitcast(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrBool fromFloat = (TZrBool)(ins->sourceType == ZR_MIR_TYPE_F64);
    TZrBool toFloat = (TZrBool)(ins->type == ZR_MIR_TYPE_F64);
    if (fromFloat && !toFloat) {
        TZrByte result = result_reg(e, ins->dst, X15);
        rr(e, 0x9E660000u, result, float_reg(e, &ins->a, D30));
        store_int(e, ins->dst, result);
    } else if (!fromFloat && toFloat) {
        TZrByte result = result_reg(e, ins->dst, D30);
        rr(e, 0x9E670000u, result, int_reg(e, &ins->a, ins->sourceType, X15));
        store_float(e, ins->dst, result);
    } else if (toFloat) {
        store_float(e, ins->dst, float_reg(e, &ins->a, D30));
    } else {
        store_int(e, ins->dst, int_reg(e, &ins->a, ins->sourceType, X15));
    }
}

static SZrArm64Mem address(SZrMachineEmitter *e, const SZrMirOperand *base, TZrInt64 offset, TZrByte scratch) {
    if (base->kind == ZR_MIR_OPERAND_FRAME) {
        return mem_at(SP, (TZrInt64)e->frame.objectOffsets[base->index] + base->imm + offset);
    }
    return mem_at(int_reg(e, base, ZR_MIR_TYPE_PTR, scratch), offset);
}

static void emit_copy(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrInt64 remaining = ins->offset;
    SZrArm64Mem destination = address(e, &ins->a, 0, X16);
    SZrArm64Mem source = address(e, &ins->b, 0, X15);
    /* Every step below must encode its offset directly because x17 carries data. */
    if (destination.base == SP && (destination.offset % 16 != 0 || destination.offset < 0 || destination.offset > 32768)) {
        add_offset(e, X16, SP, destination.offset);
        destination = mem_at(X16, 0);
    }
    if (source.base == SP && (source.offset % 16 != 0 || source.offset < 0 || source.offset > 32768)) {
        add_offset(e, X15, SP, source.offset);
        source = mem_at(X15, 0);
    }
    while (remaining > 0) {
        TZrUInt32 shift = remaining >= 16 ? 4u : remaining >= 8 ? 3u : remaining >= 4 ? 2u : 0u;
        if (shift == 4u) {
            emit(e, 0x3DC00000u | (TZrUInt32)(source.offset >> 4) << 10 | (TZrUInt32)source.base << 5 | D31);
            emit(e, 0x3D800000u | (TZrUInt32)(destination.offset >> 4) << 10 | (TZrUInt32)destination.base << 5 | D31);
        } else {
            if (source.offset >> shift >= 4096 || destination.offset >> shift >= 4096) {
                /* Only small tails of large sp-relative copies get here. */
                add_offset(e, X15, source.base, source.offset);
                add_offset(e, X16, destination.base, destination.offset);
                source = mem_at(X15, 0);
                destination = mem_at(X16, 0);
            }
            memory(e, ZR_TRUE, ZR_FALSE, shift, X17, source);
            memory(e, ZR_FALSE, ZR_FALSE, shift, X17, destination);
        }
        source.offset += (TZrInt64)1 << shift;
        destination.offset += (TZrInt64)1 << shift;
        remaining -= (TZrInt64)1 << shift;
    }
}

/* --- Calls and parameters --- */

typedef struct SZrArm64ArgumentCursor {
    TZrBool packed;             /* Apple packs stack arguments at natural size */
    TZrUInt32 ints;
    TZrUInt32 floats;
    TZrUInt32 stackSize;
} SZrArm64ArgumentCursor;

static void cursor_begin(const SZrMachineEmitter *e, SZrArm64ArgumentCursor *cursor) {
    memset(cursor, 0, sizeof(*cursor));
    cursor->packed = (TZrBool)(e->object->target.os == ZR_MACHINE_OS_DARWIN);
}

static TZrByte cursor_next(SZrArm64ArgumentCursor *cursor, EZrMirType type, TZrUInt32 *stackOffset) {
    TZrUInt32 size = cursor->packed ? zr_mir_type_size(type) : 8u;
    if (type == ZR_MIR_TYPE_F64 && cursor->floats < 8u) return (TZrByte)cursor->floats++;
    if (type != ZR_MIR_TYPE_F64 && cursor->ints < 8u) return (TZrByte)cursor->ints++;
    cursor->stackSize = (cursor->stackSize + size - 1u) & ~(size - 1u);
    *stackOffset = cursor->stackSize;
    cursor->stackSize += size;
    return ZR_MACHINE_NO_REGISTER;
}

static TZrUInt32 outgoing_size(const SZrMachineEmitter *e) {
    TZrUInt32 largest = 0u;
    for (TZrUInt32 i = 0u; i < e->function->instructionCount; ++i) {
        const SZrMirInstruction *ins = &e->function->instructions[i];
        SZrArm64ArgumentCursor cursor;
        TZrUInt32 offset;
        if (ins->opcode != ZR_MIR_OP_CALL) continue;
        cursor_begin(e, &cursor);
        for (TZrUInt32 a = 0u; a < ins->extraCount; ++a) {
            (void)cursor_next(&cursor, e->function->extras[ins->extraStart + a].type, &offset);
        }
        if (cursor.stackSize > largest) largest = cursor.stackSize;
    }
    return largest;
}

static void add_move(SZrMachineEmitter *e, SZrMachineMove *moves, TZrUInt32 *count, TZrByte destination,
                     const SZrMirOperand *operand, EZrMirType type) {
    SZrMachineMove *move = &moves[(*count)++];
    move->destination = destination;
    move->source = held(e, operand);
    move->operand = *operand;
    move->type = type;
}

static void emit_call(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    SZrMachineMove ints[9];
    SZrMachineMove floats[8];
    TZrUInt32 intCount = 0u;
    TZrUInt32 floatCount = 0u;
    SZrArm64ArgumentCursor cursor;

    cursor_begin(e, &cursor);
    for (TZrUInt32 i = 0u; i < ins->extraCount; ++i) {
        const SZrMirExtra *argument = &e->function->extras[ins->extraStart + i];
        TZrUInt32 offset = 0u;
        TZrByte reg = cursor_next(&cursor, argument->type, &offset);
        if (reg != ZR_MACHINE_NO_REGISTER) {
            if (argument->type == ZR_MIR_TYPE_F64) {
                add_move(e, floats, &floatCount, reg, &argument->operand, argument->type);
            } else {
                add_move(e, ints, &intCount, reg, &argument->operand, argument->type);
            }
        } else if (argument->type == ZR_MIR_TYPE_F64) {
            access_mem(e, ZR_FALSE, float_reg(e, &argument->operand, D30), mem_at(SP, offset), argument->type);
        } else {
            access_mem(e, ZR_FALSE, int_reg(e, &argument->operand, argument->type, X15), mem_at(SP, offset),
                       cursor.packed ? argument->type : ZR_MIR_TYPE_I64);
        }
    }
    if (ins->a.kind != ZR_MIR_OPERAND_SYMBOL) add_move(e, ints, &intCount, X16, &ins->a, ZR_MIR_TYPE_PTR);
    zr_machine_parallel_moves(e, floats, floatCount, D31, move_float);
    zr_machine_parallel_moves(e, ints, intCount, X17, move_reg);
    for (TZrUInt32 i = 0u; i < floatCount; ++i) {
        if (held(e, &floats[i].operand) == ZR_MACHINE_NO_REGISTER) {
            load_float(e, floats[i].destination, &floats[i].operand);
        }
    }
    for (TZrUInt32 i = 0u; i < intCount; ++i) {
        if (held(e, &ints[i].operand) == ZR_MACHINE_NO_REGISTER) {
            load_int(e, ints[i].destination, &ints[i].operand, ints[i].type);
        }
    }
    if (ins->a.kind == ZR_MIR_OPERAND_SYMBOL) {
        zr_machine_emit_relocation(e, ZR_MACHINE_RELOCATION_ARM64_CALL26, here(e), ins->a.index, 0);
        emit(e, 0x94000000u);
    } else {
        emit(e, 0xD63F0000u | (TZrUInt32)X16 << 5);
    }
    if (ins->dst == ZR_MIR_ID_NONE) return;
    if (ins->type == ZR_MIR_TYPE_F64) {
        store_float(e, ins->dst, 0u);
    } else {
        if (!is_wide(ins->type)) normalize(e, 0u, 0u, ins->type);
        store_int(e, ins->dst, 0u);
    }
}

static void emit_parameters(SZrMachineEmitter *e) {
    const SZrMirFunction *function = e->function;
    SZrMachineMove ints[8];
    SZrMachineMove floats[8];
    TZrUInt32 intCount = 0u;
    TZrUInt32 floatCount = 0u;
    SZrArm64ArgumentCursor cursor;

    cursor_begin(e, &cursor);
    for (TZrUInt32 i = 0u; i < function->parameterCount; ++i) {
        EZrMirType type = function->regTypes[i];
        TZrUInt32 offset = 0u;
        TZrByte reg = cursor_next(&cursor, type, &offset);
        TZrByte allocated = e->allocation.locations[i].reg;
        SZrMachineMove *move;
        if (reg == ZR_MACHINE_NO_REGISTER || e->allocation.ranges[i].useCount == 0u) continue;
        /* The caller may leave garbage above a narrow argument. */
        if (type != ZR_MIR_TYPE_F64 && !is_wide(type)) normalize(e, reg, reg, type);
        if (allocated == ZR_MACHINE_NO_REGISTER) {
            access_mem(e, ZR_FALSE, reg, slot_mem(e, i), type == ZR_MIR_TYPE_F64 ? type : ZR_MIR_TYPE_I64);
            continue;
        }
        move = type == ZR_MIR_TYPE_F64 ? &floats[floatCount++] : &ints[intCount++];
        move->destination = allocated;
        move->source = reg;
    }
    zr_machine_parallel_moves(e, floats, floatCount, D31, move_float);
    zr_machine_parallel_moves(e, ints, intCount, X17, move_reg);

    cursor_begin(e, &cursor);
    for (TZrUInt32 i = 0u; i < function->parameterCount; ++i) {
        EZrMirType type = function->regTypes[i];
        TZrUInt32 offset = 0u;
        if (cursor_next(&cursor, type, &offset) != ZR_MACHINE_NO_REGISTER ||
            e->allocation.ranges[i].useCount == 0u) {
            continue;
        }
        if (type == ZR_MIR_TYPE_F64) {
            TZrByte reg = result_reg(e, i, D30);
            access_mem(e, ZR_TRUE, reg, mem_at(X29, 16 + (TZrInt64)offset), type);
            store_float(e, i, reg);
        } else {
            TZrByte reg = result_reg(e, i, X15);
            access_mem(e, ZR_TRUE, reg, mem_at(X29, 16 + (TZrInt64)offset), type);
            store_int(e, i, reg);
        }
    }
}

/* --- Control flow --- */

static void jump(SZrMachineEmitter *e, TZrUInt32 block) {
    zr_machine_emit_fixup(e, here(e), block, FIXUP_BRANCH26, 0u);
    emit(e, 0x14000000u);
}

static void jump_if(SZrMachineEmitter *e, TZrUInt32 condition, TZrUInt32 block) {
    if (e->function->instructionCount > FAR_BRANCH_INSTRUCTIONS) {
        emit(e, 0x54000040u | (condition ^ 1u)); /* over the next instruction */
        jump(e, block);
        return;
    }
    zr_machine_emit_fixup(e, here(e), block, FIXUP_BRANCH19, 0u);
    emit(e, 0x54000000u | condition);
}

static void emit_branch(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrUInt32 condition = e->pendingCompare;
    e->pendingCompare = ZR_MIR_ID_NONE;
    if (condition == ZR_MIR_ID_NONE) {
        TZrByte reg = int_reg(e, &ins->a, ZR_MIR_TYPE_I1, X15);
        emit(e, 0x7100001Fu | (TZrUInt32)reg << 5);
        condition = NE;
    }
    if (ins->target0 == e->nextBlock) {
        jump_if(e, condition ^ 1u, ins->target1);
    } else {
        jump_if(e, condition, ins->target0);
        if (ins->target1 != e->nextBlock) jump(e, ins->target1);
    }
}

static void emit_switch(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrUInt64 lowest = 0u;
    TZrUInt32 span = 0u;
    TZrUInt32 table;
    SZrMirOperand immediate;

    if (!zr_machine_switch_is_dense(e, ins, &lowest, &span)) {
        SZrMirOperand value = ins->a;
        for (TZrUInt32 i = 0u; i < ins->extraCount; ++i) {
            const SZrMirExtra *entry = &e->function->extras[ins->extraStart + i];
            add_sub(e, ZR, &value, &entry->operand, ins->type, ZR_TRUE, ZR_TRUE);
            jump_if(e, EQ, entry->target);
        }
        if (ins->target0 != e->nextBlock) jump(e, ins->target0);
        return;
    }
    immediate = ZrCore_MachineIr_Imm((TZrInt64)lowest);
    add_sub(e, X15, &ins->a, &immediate, ins->type, ZR_TRUE, ZR_FALSE);
    load_immediate(e, X16, span);
    rrr(e, 0xEB00001Fu, 0u, X15, X16);
    jump_if(e, HI, ins->target0);
    /* 32-bit offsets relative to a table placed right after the jump. */
    emit(e, 0x10000080u | X16);                                                    /* adr x16, table */
    emit(e, 0xB8A07800u | (TZrUInt32)X15 << 16 | (TZrUInt32)X16 << 5 | X17);        /* ldrsw x17, [x16, x15, lsl 2] */
    rrr(e, 0x8B000000u, X16, X16, X17);
    emit(e, 0xD61F0000u | (TZrUInt32)X16 << 5);
    table = here(e);
    zr_machine_emit_jump_table(e, ins, lowest, span, table, FIXUP_TABLE);
}

/* Saved registers are stored in pairs, lower number at the higher address. */
static void saved_pairs(SZrMachineEmitter *e, TZrUInt32 op) {
    for (TZrUInt32 i = 0u; i + 1u < e->frame.savedCount; i += 2u) {
        TZrInt32 offset = -8 * (TZrInt32)(i + 2u);
        emit(e, op | ((TZrUInt32)(offset / 8) & 0x7Fu) << 15 | (TZrUInt32)e->frame.saved[i] << 10 |
                        (TZrUInt32)X29 << 5 | e->frame.saved[i + 1u]);
    }
}

static void emit_prologue(SZrMachineEmitter *e) {
    SZrMachineUnwind *unwind = &e->object->unwinds[e->functionIndex];

    emit(e, 0xA9BF7BFDu); /* stp x29, x30, [sp, #-16]! */
    unwind->framePushEnd = here(e) - e->functionStart;
    emit(e, 0x910003FDu); /* mov x29, sp */
    unwind->frameSetEnd = here(e) - e->functionStart;
    if (e->frame.size != 0u) add_offset(e, SP, SP, -(TZrInt64)e->frame.size);
    unwind->allocationEnd = here(e) - e->functionStart;
    saved_pairs(e, 0xA9000000u);
    unwind->frameSize = e->frame.size;
    unwind->savedCount = e->frame.savedCount;
    for (TZrUInt32 i = 0u; i < e->frame.savedCount; ++i) {
        unwind->savedRegisters[i] = e->frame.saved[i];
        unwind->savedEnd[i] = (TZrByte)(unwind->allocationEnd + 4u * (i / 2u + 1u));
    }
    unwind->prologueSize = here(e) - e->functionStart;
}

static void emit_return(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    if (ins->type == ZR_MIR_TYPE_F64) load_float(e, 0u, &ins->a);
    else if (ins->type != ZR_MIR_TYPE_VOID) load_int(e, 0u, &ins->a, ins->type);
    saved_pairs(e, 0xA9400000u);
    if (e->frame.size != 0u) emit(e, 0x910003BFu); /* mov sp, x29 */
    emit(e, 0xA8C17BFDu);                          /* ldp x29, x30, [sp], #16 */
    emit(e, 0xD65F03C0u);
}

static void emit_instruction(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    switch (ins->opcode) {
        case ZR_MIR_OP_NOP: return;
        case ZR_MIR_OP_MOV:
        case ZR_MIR_OP_ZEXT:
            if (ins->type == ZR_MIR_TYPE_F64) {
                TZrByte reg = result_reg(e, ins->dst, D30);
                load_float(e, reg, &ins->a);
                store_float(e, ins->dst, reg);
            } else {
                TZrByte reg = result_reg(e, ins->dst, X15);
                load_int(e, reg, &ins->a, ins->opcode == ZR_MIR_OP_ZEXT ? ins->sourceType : ins->type);
                store_int(e, ins->dst, reg);
            }
            return;
        case ZR_MIR_OP_ADD:
        case ZR_MIR_OP_SUB: {
            TZrByte result = result_reg(e, ins->dst, X15);
            add_sub(e, result, &ins->a, &ins->b, ins->type, (TZrBool)(ins->opcode == ZR_MIR_OP_SUB), ZR_FALSE);
            store_int(e, ins->dst, result);
            return;
        }
        case ZR_MIR_OP_MUL: emit_binary(e, ins, 0x1B007C00u); return;
        case ZR_MIR_OP_SDIV: emit_binary(e, ins, 0x1AC00C00u); return;
        case ZR_MIR_OP_UDIV: emit_binary(e, ins, 0x1AC00800u); return;
        case ZR_MIR_OP_SREM:
        case ZR_MIR_OP_UREM: emit_remainder(e, ins); return;
        case ZR_MIR_OP_AND: emit_binary(e, ins, 0x0A000000u); return;
        case ZR_MIR_OP_OR: emit_binary(e, ins, 0x2A000000u); return;
        case ZR_MIR_OP_XOR: emit_binary(e, ins, 0x4A000000u); return;
        case ZR_MIR_OP_SHL: emit_binary(e, ins, 0x1AC02000u); return;
        case ZR_MIR_OP_LSHR: emit_binary(e, ins, 0x1AC02400u); return;
        case ZR_MIR_OP_ASHR: emit_binary(e, ins, 0x1AC02800u); return;
        case ZR_MIR_OP_SADD_OVERFLOW:
        case ZR_MIR_OP_SSUB_OVERFLOW:
        case ZR_MIR_OP_SMUL_OVERFLOW:
        case ZR_MIR_OP_UADD_OVERFLOW:
        case ZR_MIR_OP_USUB_OVERFLOW:
        case ZR_MIR_OP_UMUL_OVERFLOW: emit_overflow(e, ins); return;
        case ZR_MIR_OP_FADD: emit_float_binary(e, ins, 0x1E602800u); return;
        case ZR_MIR_OP_FSUB: emit_float_binary(e, ins, 0x1E603800u); return;
        case ZR_MIR_OP_FMUL: emit_float_binary(e, ins, 0x1E600800u); return;
        case ZR_MIR_OP_FDIV: emit_float_binary(e, ins, 0x1E601800u); return;
        case ZR_MIR_OP_FNEG: {
            TZrByte result = result_reg(e, ins->dst, D30);
            rr(e, 0x1E614000u, result, float_reg(e, &ins->a, D30));
            store_float(e, ins->dst, result);
            return;
        }
        case ZR_MIR_OP_ICMP:
            add_sub(e, ZR, &ins->a, &ins->b, ins->type, ZR_TRUE, ZR_TRUE);
            finish_condition(e, ins->dst, predicate_condition(ins->predicate));
            return;
        case ZR_MIR_OP_FCMP: {
            TZrByte left = float_reg(e, &ins->a, D30);
            TZrByte right = float_reg(e, &ins->b, D31);
            rrr(e, 0x1E602000u, 0u, left, right);
            finish_condition(e, ins->dst, predicate_condition(ins->predicate));
            return;
        }
        case ZR_MIR_OP_SELECT: emit_select(e, ins); return;
        case ZR_MIR_OP_SEXT: emit_sign_extend(e, ins); return;
        case ZR_MIR_OP_TRUNC: {
            TZrByte result = result_reg(e, ins->dst, X15);
            normalize(e, result, int_reg(e, &ins->a, ins->sourceType, X15), ins->type);
            store_int(e, ins->dst, result);
            return;
        }
        case ZR_MIR_OP_BITCAST: emit_bitcast(e, ins); return;
        case ZR_MIR_OP_SITOFP:
        case ZR_MIR_OP_UITOFP: {
            TZrByte result = result_reg(e, ins->dst, D30);
            rr(e, (ins->opcode == ZR_MIR_OP_SITOFP ? 0x1E620000u : 0x1E630000u) | sf(ins->sourceType), result,
               int_reg(e, &ins->a, ins->sourceType, X15));
            store_float(e, ins->dst, result);
            return;
        }
        case ZR_MIR_OP_FPTOSI:
        case ZR_MIR_OP_FPTOUI: {
            TZrByte result = result_reg(e, ins->dst, X15);
            rr(e, (ins->opcode == ZR_MIR_OP_FPTOSI ? 0x1E780000u : 0x1E790000u) | sf(ins->type), result,
               float_reg(e, &ins->a, D30));
            store_int(e, ins->dst, result);
            return;
        }
        case ZR_MIR_OP_LOAD: {
            SZrArm64Mem mem = address(e, &ins->a, ins->offset, X16);
            if (ins->type == ZR_MIR_TYPE_F64) {
                TZrByte reg = result_reg(e, ins->dst, D30);
                access_mem(e, ZR_TRUE, reg, mem, ins->type);
                store_float(e, ins->dst, reg);
            } else {
                TZrByte reg = result_reg(e, ins->dst, X15);
                access_mem(e, ZR_TRUE, reg, mem, ins->type);
                store_int(e, ins->dst, reg);
            }
            return;
        }
        case ZR_MIR_OP_STORE: {
            TZrBool zero = (TZrBool)(ins->a.kind == ZR_MIR_OPERAND_IMM &&
                                     zr_mir_immediate(ins->type, ins->a.imm) == 0u);
            EZrMirType type = zero && ins->type == ZR_MIR_TYPE_F64 ? ZR_MIR_TYPE_I64 : ins->type;
            TZrByte value = zero ? ZR
                            : type == ZR_MIR_TYPE_F64 ? float_reg(e, &ins->a, D30)
                                                      : int_reg(e, &ins->a, type, X15);
            access_mem(e, ZR_FALSE, value, address(e, &ins->b, ins->offset, X16), type);
            return;
        }
        case ZR_MIR_OP_COPY: emit_copy(e, ins); return;
        case ZR_MIR_OP_CALL: emit_call(e, ins); return;
        case ZR_MIR_OP_BR:
            if (ins->target0 != e->nextBlock) jump(e, ins->target0);
            return;
        case ZR_MIR_OP_CONDBR: emit_branch(e, ins); return;
        case ZR_MIR_OP_SWITCH: emit_switch(e, ins); return;
        case ZR_MIR_OP_RET: emit_return(e, ins); return;
        case ZR_MIR_OP_UNREACHABLE: emit(e, 0xD4200020u); return; /* brk #1 */
        default:
            zr_machine_emit_fail(e, ZR_MACHINE_INVALID_IR, "unknown opcode");
    }
}

void zr_machine_arm64_emit_function(SZrMachineEmitter *e) {
    const SZrMirFunction *function = e->function;

    /* Save whole pairs: the store instructions and compact unwind both need them. */
    for (TZrUInt32 r = 19u; r < 29u; r += 2u) {
        if ((e->allocation.usedCalleeSaved >> r & 3u) != 0u) e->allocation.usedCalleeSaved |= 3u << r;
    }
    zr_machine_layout_frame(e, outgoing_size(e));
    if (e->status != ZR_MACHINE_OK) return;
    emit_prologue(e);
    emit_parameters(e);
    for (TZrUInt32 b = 0u; b < function->blockOrderCount && e->status == ZR_MACHINE_OK; ++b) {
        const SZrMirBlock *block = &function->blocks[function->blockOrder[b]];
        e->blockOffsets[function->blockOrder[b]] = here(e);
        e->nextBlock = b + 1u < function->blockOrderCount ? function->blockOrder[b + 1u] : ZR_MIR_ID_NONE;
        for (TZrUInt32 i = 0u; i < block->instructionCount; ++i) {
            e->instructionIndex = block->firstInstruction + i;
            emit_instruction(e, &function->instructions[e->instructionIndex]);
        }
    }
    for (TZrUInt32 i = 0u; i < e->fixupCount && !e->text->outOfMemory; ++i) {
        const SZrMachineFixup *fixup = &e->fixups[i];
        TZrInt64 target = e->blockOffsets[fixup->block];
        TZrInt64 words;
        TZrUInt32 word;
        if (fixup->kind == FIXUP_TABLE) {
            zr_machine_buffer_patch(e->text, fixup->offset, (TZrUInt64)(target - (TZrInt64)fixup->base), 4u);
            continue;
        }
        words = (target - (TZrInt64)fixup->offset) / 4;
        memcpy(&word, e->text->bytes + fixup->offset, sizeof(word));
        if (fixup->kind == FIXUP_BRANCH26) {
            if (words < -(1 << 25) || words >= 1 << 25) {
                zr_machine_emit_fail(e, ZR_MACHINE_RANGE, "branch is out of range");
            }
            word |= (TZrUInt32)words & 0x03FFFFFFu;
        } else {
            if (words < -(1 << 18) || words >= 1 << 18) {
                zr_machine_emit_fail(e, ZR_MACHINE_RANGE, "conditional branch is out of range");
            }
            word |= ((TZrUInt32)words & 0x7FFFFu) << 5;
        }
        zr_machine_buffer_patch(e->text, fixup->offset, word, 4u);
    }
}
