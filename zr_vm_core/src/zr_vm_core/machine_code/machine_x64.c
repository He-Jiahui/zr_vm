/* x86-64 encoder for the platform IR (System V and Windows calling conventions).
 *
 * rax, rcx, rdx, xmm0 and xmm1 are never allocated; every instruction sequence
 * below may use them.  rbp holds the frame, rsp is constant after the prologue. */
#include "machine_internal.h"

enum {
    RAX = 0, RCX = 1, RDX = 2, RBX = 3, RSP = 4, RBP = 5, RSI = 6, RDI = 7,
    R8 = 8, R9 = 9, R11 = 11, R12 = 12
};

#define RIP ((TZrByte)0xFEu)
#define XMM0 ((TZrByte)0u)
#define XMM1 ((TZrByte)1u)

/* Condition codes; the last two need the parity flag as well. */
enum {
    CC_O = 0x0, CC_B = 0x2, CC_AE = 0x3, CC_E = 0x4, CC_NE = 0x5, CC_BE = 0x6, CC_A = 0x7,
    CC_S = 0x8, CC_P = 0xA, CC_L = 0xC, CC_GE = 0xD, CC_LE = 0xE, CC_G = 0xF,
    CC_FLOAT_EQ = 0x100, CC_FLOAT_NE = 0x101
};

enum { FIXUP_REL32 = 0, FIXUP_TABLE = 1 };

typedef struct SZrX64Mem {
    TZrByte base;               /* general register, or RIP with symbol */
    TZrInt32 disp;
    TZrUInt32 symbol;
} SZrX64Mem;

#define MASK(reg) (1u << (reg))

void zr_machine_x64_registers(EZrMachineOs os, SZrMachineRegisterSet *registers) {
    if (os == ZR_MACHINE_OS_WINDOWS) {
        registers->callerSaved = 0x0F00u;                                       /* r8-r11 */
        registers->calleeSaved = 0xF000u | MASK(RBX) | MASK(RSI) | MASK(RDI);   /* r12-r15 */
        registers->floatCallerSaved = 0x003Cu;                                  /* xmm2-xmm5 */
    } else {
        registers->callerSaved = 0x0F00u | MASK(RSI) | MASK(RDI);
        registers->calleeSaved = 0xF000u | MASK(RBX);
        registers->floatCallerSaved = 0xFFFCu;
    }
}

static TZrUInt32 here(const SZrMachineEmitter *e) {
    return (TZrUInt32)e->text->size;
}

static void byte(SZrMachineEmitter *e, TZrUInt32 value) {
    zr_machine_buffer_int(e->text, value, 1u);
}

static void word32(SZrMachineEmitter *e, TZrUInt32 value) {
    zr_machine_buffer_int(e->text, value, 4u);
}

/* prefix is a mandatory prefix or zero; opcodes above 0xFF carry the 0F escape. */
static void opcode(SZrMachineEmitter *e, TZrUInt32 prefix, TZrBool wide, TZrUInt32 op, TZrByte reg, TZrByte base,
                   TZrBool forceRex) {
    TZrUInt32 rex = 0x40u | (wide ? 8u : 0u) | (reg >= 8u ? 4u : 0u) | (base >= 8u && base != RIP ? 1u : 0u);
    if (prefix != 0u) byte(e, prefix);
    if (rex != 0x40u || forceRex) byte(e, rex);
    if (op > 0xFFu) byte(e, op >> 8);
    byte(e, op & 0xFFu);
}

static void op_reg(SZrMachineEmitter *e, TZrUInt32 prefix, TZrBool wide, TZrUInt32 op, TZrByte reg, TZrByte rm) {
    opcode(e, prefix, wide, op, reg, rm, ZR_FALSE);
    byte(e, 0xC0u | (reg & 7u) << 3 | (rm & 7u));
}

/* Byte-register form: spl, bpl, sil and dil exist only with a REX prefix. */
static void op_reg8(SZrMachineEmitter *e, TZrUInt32 op, TZrByte reg, TZrByte rm) {
    opcode(e, 0u, ZR_FALSE, op, reg, rm, ZR_TRUE);
    byte(e, 0xC0u | (reg & 7u) << 3 | (rm & 7u));
}

static void op_mem(SZrMachineEmitter *e, TZrUInt32 prefix, TZrBool wide, TZrUInt32 op, TZrByte reg,
                   SZrX64Mem mem, TZrBool byteReg) {
    TZrUInt32 field = (reg & 7u) << 3;
    opcode(e, prefix, wide, op, reg, mem.base, byteReg);
    if (mem.base == RIP) {
        byte(e, field | 5u);
        zr_machine_emit_relocation(e, ZR_MACHINE_RELOCATION_X64_PC32, here(e), mem.symbol, (TZrInt64)mem.disp - 4);
        word32(e, 0u);
        return;
    }
    if (mem.disp == 0 && (mem.base & 7u) != RBP) {
        byte(e, field | (mem.base & 7u));
    } else if (mem.disp >= -128 && mem.disp <= 127) {
        byte(e, 0x40u | field | (mem.base & 7u));
    } else {
        byte(e, 0x80u | field | (mem.base & 7u));
    }
    if ((mem.base & 7u) == RSP) byte(e, 0x24u);
    if (mem.disp == 0 && (mem.base & 7u) != RBP) return;
    if (mem.disp >= -128 && mem.disp <= 127) byte(e, (TZrUInt32)mem.disp & 0xFFu);
    else word32(e, (TZrUInt32)mem.disp);
}

static SZrX64Mem mem_at(TZrByte base, TZrInt64 disp) {
    SZrX64Mem mem;
    mem.base = base;
    mem.disp = (TZrInt32)disp;
    mem.symbol = ZR_MIR_ID_NONE;
    return mem;
}

static SZrX64Mem slot_mem(const SZrMachineEmitter *e, TZrUInt32 reg) {
    return mem_at(RSP, (TZrInt64)e->frame.spillBase + 8 * (TZrInt64)e->allocation.locations[reg].slot);
}

static TZrBool is_wide(EZrMirType type) {
    return (TZrBool)(type == ZR_MIR_TYPE_I64 || type == ZR_MIR_TYPE_PTR);
}

static void move_reg(SZrMachineEmitter *e, TZrByte destination, TZrByte source) {
    if (destination != source) op_reg(e, 0u, ZR_TRUE, 0x8Bu, destination, source);
}

static void move_float(SZrMachineEmitter *e, TZrByte destination, TZrByte source) {
    if (destination != source) op_reg(e, 0u, ZR_FALSE, 0x0F28u, destination, source);
}

/* Leaves the flags alone. */
static void load_immediate(SZrMachineEmitter *e, TZrByte reg, TZrUInt64 value) {
    if (value <= UINT32_MAX) {
        opcode(e, 0u, ZR_FALSE, 0xB8u + (reg & 7u), 0u, reg, ZR_FALSE);
        word32(e, (TZrUInt32)value);
    } else if (value >= (TZrUInt64)INT64_MIN + 0x7FFFFFFF80000000ull) {
        op_reg(e, 0u, ZR_TRUE, 0xC7u, 0u, reg);
        word32(e, (TZrUInt32)value);
    } else {
        opcode(e, 0u, ZR_TRUE, 0xB8u + (reg & 7u), 0u, reg, ZR_FALSE);
        zr_machine_buffer_int(e->text, value, 8u);
    }
}

/* Register that already holds an operand, or none. */
static TZrByte held(const SZrMachineEmitter *e, const SZrMirOperand *operand) {
    return operand->kind == ZR_MIR_OPERAND_REG ? e->allocation.locations[operand->index].reg : ZR_MACHINE_NO_REGISTER;
}

static TZrBool is_float_reg(const SZrMachineEmitter *e, const SZrMirOperand *operand) {
    return (TZrBool)(operand->kind == ZR_MIR_OPERAND_REG &&
                     e->function->regTypes[operand->index] == ZR_MIR_TYPE_F64);
}

static void load_int(SZrMachineEmitter *e, TZrByte reg, const SZrMirOperand *operand, EZrMirType type) {
    SZrX64Mem mem;
    switch (operand->kind) {
        case ZR_MIR_OPERAND_REG:
            if (held(e, operand) == ZR_MACHINE_NO_REGISTER) {
                op_mem(e, 0u, ZR_TRUE, 0x8Bu, reg, slot_mem(e, operand->index), ZR_FALSE);
            } else {
                move_reg(e, reg, held(e, operand));
            }
            return;
        case ZR_MIR_OPERAND_IMM:
            load_immediate(e, reg, zr_mir_immediate(type, operand->imm));
            return;
        case ZR_MIR_OPERAND_SYMBOL:
            mem = mem_at(RIP, operand->imm);
            mem.symbol = operand->index;
            op_mem(e, 0u, ZR_TRUE, 0x8Du, reg, mem, ZR_FALSE);
            return;
        case ZR_MIR_OPERAND_FRAME:
            op_mem(e, 0u, ZR_TRUE, 0x8Du, reg,
                   mem_at(RSP, (TZrInt64)e->frame.objectOffsets[operand->index] + operand->imm), ZR_FALSE);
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

/* An F64 immediate goes through rax. */
static void load_float(SZrMachineEmitter *e, TZrByte reg, const SZrMirOperand *operand) {
    if (operand->kind == ZR_MIR_OPERAND_REG) {
        if (held(e, operand) == ZR_MACHINE_NO_REGISTER) {
            op_mem(e, 0xF2u, ZR_FALSE, 0x0F10u, reg, slot_mem(e, operand->index), ZR_FALSE);
        } else {
            move_float(e, reg, held(e, operand));
        }
    } else if (operand->imm == 0) {
        op_reg(e, 0u, ZR_FALSE, 0x0F57u, reg, reg);
    } else {
        load_immediate(e, RAX, (TZrUInt64)operand->imm);
        op_reg(e, 0x66u, ZR_TRUE, 0x0F6Eu, reg, RAX);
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
        op_mem(e, 0u, ZR_TRUE, 0x89u, source, slot_mem(e, reg), ZR_FALSE);
    }
}

static void store_float(SZrMachineEmitter *e, TZrUInt32 reg, TZrByte source) {
    if (e->allocation.locations[reg].reg != ZR_MACHINE_NO_REGISTER) {
        move_float(e, e->allocation.locations[reg].reg, source);
    } else {
        op_mem(e, 0xF2u, ZR_FALSE, 0x0F11u, source, slot_mem(e, reg), ZR_FALSE);
    }
}

/* Clears the bits above a narrow type. */
static void normalize(SZrMachineEmitter *e, TZrByte destination, TZrByte source, EZrMirType type) {
    switch (type) {
        case ZR_MIR_TYPE_I1:
            if (destination != source) op_reg(e, 0u, ZR_FALSE, 0x8Bu, destination, source);
            op_reg(e, 0u, ZR_FALSE, 0x83u, 4u, destination);
            byte(e, 1u);
            return;
        case ZR_MIR_TYPE_I8: op_reg8(e, 0x0FB6u, destination, source); return;
        case ZR_MIR_TYPE_I16: op_reg(e, 0u, ZR_FALSE, 0x0FB7u, destination, source); return;
        case ZR_MIR_TYPE_I32: op_reg(e, 0u, ZR_FALSE, 0x8Bu, destination, source); return;
        default: move_reg(e, destination, source); return;
    }
}

enum { ALU_ADD = 0, ALU_OR = 1, ALU_AND = 4, ALU_SUB = 5, ALU_XOR = 6, ALU_CMP = 7 };

/* reg = reg op operand; a wide immediate or an address goes through rcx. */
static void alu(SZrMachineEmitter *e, TZrUInt32 operation, TZrByte reg, const SZrMirOperand *operand, EZrMirType type) {
    TZrBool wide = is_wide(type);
    if (operand->kind == ZR_MIR_OPERAND_IMM) {
        TZrUInt64 bits = zr_mir_immediate(type, operand->imm);
        TZrInt64 value = wide ? (TZrInt64)bits : (TZrInt64)(TZrInt32)(TZrUInt32)bits;
        if (value >= INT32_MIN && value <= INT32_MAX) {
            if (operation == ALU_CMP && value == 0) {
                op_reg(e, 0u, wide, 0x85u, reg, reg);
            } else if (value >= -128 && value <= 127) {
                op_reg(e, 0u, wide, 0x83u, (TZrByte)operation, reg);
                byte(e, (TZrUInt32)value & 0xFFu);
            } else {
                op_reg(e, 0u, wide, 0x81u, (TZrByte)operation, reg);
                word32(e, (TZrUInt32)value);
            }
            return;
        }
    }
    if (operand->kind == ZR_MIR_OPERAND_REG && held(e, operand) == ZR_MACHINE_NO_REGISTER) {
        op_mem(e, 0u, wide, operation * 8u + 3u, reg, slot_mem(e, operand->index), ZR_FALSE);
        return;
    }
    op_reg(e, 0u, wide, operation * 8u + 3u, reg, int_reg(e, operand, type, RCX));
}

static void emit_binary(SZrMachineEmitter *e, const SZrMirInstruction *ins, TZrUInt32 operation, TZrBool commutes) {
    const SZrMirOperand *left = &ins->a;
    const SZrMirOperand *right = &ins->b;
    TZrByte result = result_reg(e, ins->dst, RAX);

    if (commutes && held(e, right) == result) {
        left = &ins->b;
        right = &ins->a;
    }
    if (operation == ALU_ADD && right->kind == ZR_MIR_OPERAND_IMM && held(e, left) != ZR_MACHINE_NO_REGISTER &&
        held(e, left) != result) {
        TZrInt64 value = is_wide(ins->type) ? right->imm : (TZrInt64)(TZrInt32)(TZrUInt32)right->imm;
        if (value >= INT32_MIN && value <= INT32_MAX) {
            op_mem(e, 0u, is_wide(ins->type), 0x8Du, result, mem_at(held(e, left), value), ZR_FALSE);
            store_int(e, ins->dst, result);
            return;
        }
    }
    if (held(e, right) == result) result = RAX;
    load_int(e, result, left, ins->type);
    alu(e, operation, result, right, ins->type);
    store_int(e, ins->dst, result);
}

static void emit_multiply(SZrMachineEmitter *e, TZrByte result, const SZrMirOperand *right, EZrMirType type) {
    op_reg(e, 0u, is_wide(type), 0x0FAFu, result, int_reg(e, right, type, RCX));
}

static void emit_divide(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrBool isSigned = (TZrBool)(ins->opcode == ZR_MIR_OP_SDIV || ins->opcode == ZR_MIR_OP_SREM);
    TZrBool remainder = (TZrBool)(ins->opcode == ZR_MIR_OP_SREM || ins->opcode == ZR_MIR_OP_UREM);
    TZrBool wide = is_wide(ins->type);
    TZrByte divisor = int_reg(e, &ins->b, ins->type, RCX);

    load_int(e, RAX, &ins->a, ins->type);
    if (isSigned) opcode(e, 0u, wide, 0x99u, 0u, 0u, ZR_FALSE);
    else op_reg(e, 0u, ZR_FALSE, 0x33u, RDX, RDX);
    op_reg(e, 0u, wide, 0xF7u, isSigned ? 7u : 6u, divisor);
    store_int(e, ins->dst, remainder ? RDX : RAX);
}

static void emit_shift(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrByte digit = ins->opcode == ZR_MIR_OP_SHL ? 4u : ins->opcode == ZR_MIR_OP_LSHR ? 5u : 7u;
    TZrByte result = result_reg(e, ins->dst, RAX);
    if (ins->b.kind == ZR_MIR_OPERAND_IMM) {
        load_int(e, result, &ins->a, ins->type);
        op_reg(e, 0u, is_wide(ins->type), 0xC1u, digit, result);
        byte(e, (TZrUInt32)ins->b.imm & (is_wide(ins->type) ? 63u : 31u));
    } else {
        load_int(e, RCX, &ins->b, ins->type);
        load_int(e, result, &ins->a, ins->type);
        op_reg(e, 0u, is_wide(ins->type), 0xD3u, digit, result);
    }
    store_int(e, ins->dst, result);
}

/* Records or materializes a condition; a materialized one goes through scratch. */
static void finish_condition(SZrMachineEmitter *e, TZrUInt32 reg, TZrUInt32 condition, TZrByte scratch) {
    if (zr_machine_folds_into_branch(e, e->instructionIndex, reg)) {
        e->pendingCompare = condition;
        return;
    }
    if (condition == CC_FLOAT_EQ || condition == CC_FLOAT_NE) {
        /* Equal means ZF set and PF clear. */
        op_reg8(e, condition == CC_FLOAT_EQ ? 0x0F9Bu : 0x0F9Au, 0u, RDX);
        op_reg8(e, condition == CC_FLOAT_EQ ? 0x0F94u : 0x0F95u, 0u, scratch);
        op_reg8(e, condition == CC_FLOAT_EQ ? 0x22u : 0x0Au, scratch, RDX);
    } else {
        op_reg8(e, 0x0F90u + condition, 0u, scratch);
    }
    op_reg8(e, 0x0FB6u, scratch, scratch);
    store_int(e, reg, scratch);
}

static void emit_overflow(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrUInt32 condition = CC_O;
    load_int(e, RAX, &ins->a, ins->type);
    switch (ins->opcode) {
        case ZR_MIR_OP_SADD_OVERFLOW: alu(e, ALU_ADD, RAX, &ins->b, ins->type); break;
        case ZR_MIR_OP_SSUB_OVERFLOW: alu(e, ALU_SUB, RAX, &ins->b, ins->type); break;
        case ZR_MIR_OP_SMUL_OVERFLOW: emit_multiply(e, RAX, &ins->b, ins->type); break;
        case ZR_MIR_OP_UADD_OVERFLOW: alu(e, ALU_ADD, RAX, &ins->b, ins->type); condition = CC_B; break;
        case ZR_MIR_OP_USUB_OVERFLOW: alu(e, ALU_SUB, RAX, &ins->b, ins->type); condition = CC_B; break;
        default: op_reg(e, 0u, ZR_TRUE, 0xF7u, 4u, int_reg(e, &ins->b, ins->type, RCX)); break;
    }
    store_int(e, ins->dst, RAX); /* moves keep the flags */
    finish_condition(e, ins->dst2, condition, RCX);
}

static TZrUInt32 int_condition(EZrMirPredicate predicate) {
    switch (predicate) {
        case ZR_MIR_EQ: return CC_E;
        case ZR_MIR_NE: return CC_NE;
        case ZR_MIR_SLT: return CC_L;
        case ZR_MIR_SLE: return CC_LE;
        case ZR_MIR_SGT: return CC_G;
        case ZR_MIR_SGE: return CC_GE;
        case ZR_MIR_ULT: return CC_B;
        case ZR_MIR_ULE: return CC_BE;
        case ZR_MIR_UGT: return CC_A;
        default: return CC_AE;
    }
}

static void emit_float_compare(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    /* ucomisd sets CF for unordered, so less-than is tested as swapped above. */
    TZrBool swapped = (TZrBool)(ins->predicate == ZR_MIR_FLT || ins->predicate == ZR_MIR_FLE);
    TZrByte left = float_reg(e, swapped ? &ins->b : &ins->a, XMM0);
    TZrByte right = float_reg(e, swapped ? &ins->a : &ins->b, XMM1);
    TZrUInt32 condition = CC_AE;
    op_reg(e, 0x66u, ZR_FALSE, 0x0F2Eu, left, right);
    if (ins->predicate == ZR_MIR_FEQ) condition = CC_FLOAT_EQ;
    else if (ins->predicate == ZR_MIR_FNE) condition = CC_FLOAT_NE;
    else if (ins->predicate == ZR_MIR_FLT || ins->predicate == ZR_MIR_FGT) condition = CC_A;
    finish_condition(e, ins->dst, condition, RAX);
}

static void emit_float_binary(SZrMachineEmitter *e, const SZrMirInstruction *ins, TZrUInt32 op, TZrBool commutes) {
    const SZrMirOperand *left = &ins->a;
    const SZrMirOperand *right = &ins->b;
    TZrByte result = result_reg(e, ins->dst, XMM0);
    TZrByte source;
    if (commutes && held(e, right) == result) {
        left = &ins->b;
        right = &ins->a;
    }
    if (held(e, right) == result) result = XMM0;
    load_float(e, result, left);
    source = float_reg(e, right, XMM1);
    op_reg(e, 0xF2u, ZR_FALSE, op, result, source);
    store_float(e, ins->dst, result);
}

static TZrUInt32 short_jump(SZrMachineEmitter *e, TZrUInt32 op) {
    byte(e, op);
    byte(e, 0u);
    return here(e);
}

static void short_target(SZrMachineEmitter *e, TZrUInt32 from) {
    zr_machine_buffer_patch(e->text, from - 1u, here(e) - from, 1u);
}

static void emit_select(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    load_int(e, RDX, &ins->a, ZR_MIR_TYPE_I1);
    if (ins->type == ZR_MIR_TYPE_F64) {
        TZrUInt32 skip;
        load_float(e, XMM0, &ins->b);
        op_reg(e, 0u, ZR_FALSE, 0x85u, RDX, RDX);
        skip = short_jump(e, 0x70u + CC_NE);
        load_float(e, XMM0, &ins->c);
        short_target(e, skip);
        store_float(e, ins->dst, XMM0);
        return;
    }
    load_int(e, RAX, &ins->b, ins->type);
    load_int(e, RCX, &ins->c, ins->type);
    op_reg(e, 0u, ZR_FALSE, 0x85u, RDX, RDX);
    op_reg(e, 0u, ZR_TRUE, 0x0F40u + CC_E, RAX, RCX);
    store_int(e, ins->dst, RAX);
}

static void int_to_float(SZrMachineEmitter *e, TZrByte destination, TZrByte source, TZrBool wide) {
    op_reg(e, 0u, ZR_FALSE, 0x0F57u, destination, destination);
    op_reg(e, 0xF2u, wide, 0x0F2Au, destination, source);
}

static void emit_unsigned_to_float(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrUInt32 large;
    TZrUInt32 done;
    load_int(e, RAX, &ins->a, ins->sourceType);
    if (!is_wide(ins->sourceType)) {
        int_to_float(e, XMM0, RAX, ZR_TRUE);
        store_float(e, ins->dst, XMM0);
        return;
    }
    op_reg(e, 0u, ZR_TRUE, 0x85u, RAX, RAX);
    large = short_jump(e, 0x70u + CC_S);
    int_to_float(e, XMM0, RAX, ZR_TRUE);
    done = short_jump(e, 0xEBu);
    short_target(e, large);
    /* Halve with the lost bit kept sticky so that doubling rounds once. */
    move_reg(e, RCX, RAX);
    op_reg(e, 0u, ZR_TRUE, 0xD1u, 5u, RCX);
    op_reg(e, 0u, ZR_FALSE, 0x83u, 4u, RAX);
    byte(e, 1u);
    op_reg(e, 0u, ZR_TRUE, 0x0Bu, RCX, RAX);
    int_to_float(e, XMM0, RCX, ZR_TRUE);
    op_reg(e, 0xF2u, ZR_FALSE, 0x0F58u, XMM0, XMM0);
    short_target(e, done);
    store_float(e, ins->dst, XMM0);
}

static void emit_float_to_unsigned(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrUInt32 large;
    TZrUInt32 done;
    load_float(e, XMM0, &ins->a);
    if (ins->type == ZR_MIR_TYPE_I32) {
        op_reg(e, 0xF2u, ZR_TRUE, 0x0F2Cu, RAX, XMM0);
        op_reg(e, 0u, ZR_FALSE, 0x8Bu, RAX, RAX);
        store_int(e, ins->dst, RAX);
        return;
    }
    load_immediate(e, RAX, 0x43E0000000000000ull); /* 2^63 */
    op_reg(e, 0x66u, ZR_TRUE, 0x0F6Eu, XMM1, RAX);
    op_reg(e, 0x66u, ZR_FALSE, 0x0F2Eu, XMM0, XMM1);
    large = short_jump(e, 0x70u + CC_AE);
    op_reg(e, 0xF2u, ZR_TRUE, 0x0F2Cu, RAX, XMM0);
    done = short_jump(e, 0xEBu);
    short_target(e, large);
    op_reg(e, 0xF2u, ZR_FALSE, 0x0F5Cu, XMM0, XMM1);
    op_reg(e, 0xF2u, ZR_TRUE, 0x0F2Cu, RAX, XMM0);
    op_reg(e, 0u, ZR_TRUE, 0x0FBAu, 7u, RAX);
    byte(e, 63u);
    short_target(e, done);
    store_int(e, ins->dst, RAX);
}

static void emit_sign_extend(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrByte source = int_reg(e, &ins->a, ins->sourceType, RAX);
    TZrBool wide = is_wide(ins->type);
    switch (ins->sourceType) {
        case ZR_MIR_TYPE_I1:
            move_reg(e, RAX, source);
            op_reg(e, 0u, wide, 0xF7u, 3u, RAX);
            break;
        case ZR_MIR_TYPE_I8:
            opcode(e, 0u, wide, 0x0FBEu, RAX, source, ZR_TRUE);
            byte(e, 0xC0u | (source & 7u));
            break;
        case ZR_MIR_TYPE_I16: op_reg(e, 0u, wide, 0x0FBFu, RAX, source); break;
        default: op_reg(e, 0u, ZR_TRUE, 0x63u, RAX, source); break;
    }
    if (zr_mir_type_size(ins->type) < 4u) normalize(e, RAX, RAX, ins->type);
    store_int(e, ins->dst, RAX);
}

static void emit_bitcast(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrBool fromFloat = (TZrBool)(ins->sourceType == ZR_MIR_TYPE_F64);
    TZrBool toFloat = (TZrBool)(ins->type == ZR_MIR_TYPE_F64);
    if (fromFloat && !toFloat) {
        op_reg(e, 0x66u, ZR_TRUE, 0x0F7Eu, float_reg(e, &ins->a, XMM0), RAX);
        store_int(e, ins->dst, RAX);
    } else if (!fromFloat && toFloat) {
        op_reg(e, 0x66u, ZR_TRUE, 0x0F6Eu, XMM0, int_reg(e, &ins->a, ins->sourceType, RAX));
        store_float(e, ins->dst, XMM0);
    } else if (toFloat) {
        store_float(e, ins->dst, float_reg(e, &ins->a, XMM0));
    } else {
        store_int(e, ins->dst, int_reg(e, &ins->a, ins->sourceType, RAX));
    }
}

static SZrX64Mem address(SZrMachineEmitter *e, const SZrMirOperand *base, TZrInt64 offset, TZrByte scratch) {
    SZrX64Mem mem;
    TZrInt64 total = base->imm + offset;
    if (base->kind == ZR_MIR_OPERAND_FRAME) {
        total += e->frame.objectOffsets[base->index];
        if (total >= INT32_MIN && total <= INT32_MAX) return mem_at(RSP, total);
    } else if (base->kind == ZR_MIR_OPERAND_SYMBOL && total >= 0 && total <= INT32_MAX / 2) {
        mem = mem_at(RIP, total);
        mem.symbol = base->index;
        return mem;
    }
    return mem_at(int_reg(e, base, ZR_MIR_TYPE_PTR, scratch), offset);
}

static void load_mem(SZrMachineEmitter *e, TZrByte reg, SZrX64Mem mem, EZrMirType type) {
    switch (type) {
        case ZR_MIR_TYPE_I1:
        case ZR_MIR_TYPE_I8: op_mem(e, 0u, ZR_FALSE, 0x0FB6u, reg, mem, ZR_FALSE); return;
        case ZR_MIR_TYPE_I16: op_mem(e, 0u, ZR_FALSE, 0x0FB7u, reg, mem, ZR_FALSE); return;
        case ZR_MIR_TYPE_F64: op_mem(e, 0xF2u, ZR_FALSE, 0x0F10u, reg, mem, ZR_FALSE); return;
        default: op_mem(e, 0u, is_wide(type), 0x8Bu, reg, mem, ZR_FALSE); return;
    }
}

static void store_mem(SZrMachineEmitter *e, SZrX64Mem mem, TZrByte reg, EZrMirType type) {
    switch (type) {
        case ZR_MIR_TYPE_I1:
        case ZR_MIR_TYPE_I8: op_mem(e, 0u, ZR_FALSE, 0x88u, reg, mem, ZR_TRUE); return;
        case ZR_MIR_TYPE_I16: op_mem(e, 0x66u, ZR_FALSE, 0x89u, reg, mem, ZR_FALSE); return;
        case ZR_MIR_TYPE_F64: op_mem(e, 0xF2u, ZR_FALSE, 0x0F11u, reg, mem, ZR_FALSE); return;
        default: op_mem(e, 0u, is_wide(type), 0x89u, reg, mem, ZR_FALSE); return;
    }
}

static void emit_store(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    SZrX64Mem mem = address(e, &ins->b, ins->offset, RCX);
    TZrByte value = held(e, &ins->a);

    if (value != ZR_MACHINE_NO_REGISTER) {
        store_mem(e, mem, value, ins->type);
        return;
    }
    if (ins->a.kind == ZR_MIR_OPERAND_IMM && mem.base != RIP && zr_mir_type_size(ins->type) >= 4u) {
        TZrBool wide = (TZrBool)(ins->type != ZR_MIR_TYPE_I32);
        if (!wide || (ins->a.imm >= INT32_MIN && ins->a.imm <= INT32_MAX)) {
            op_mem(e, 0u, wide, 0xC7u, 0u, mem, ZR_FALSE);
            word32(e, (TZrUInt32)ins->a.imm);
            return;
        }
    }
    /* A spilled float is copied as raw bits. */
    load_int(e, RAX, &ins->a, ins->type);
    store_mem(e, mem, RAX, ins->type == ZR_MIR_TYPE_F64 ? ZR_MIR_TYPE_I64 : ins->type);
}

static void emit_copy(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    SZrX64Mem destination = address(e, &ins->a, 0, RCX);
    SZrX64Mem source = address(e, &ins->b, 0, RDX);
    TZrInt64 remaining = ins->offset;

    while (remaining > 0) {
        TZrInt32 step = remaining >= 16 ? 16 : remaining >= 8 ? 8 : remaining >= 4 ? 4 : 1;
        if (step == 16) {
            op_mem(e, 0u, ZR_FALSE, 0x0F10u, XMM0, source, ZR_FALSE);
            op_mem(e, 0u, ZR_FALSE, 0x0F11u, XMM0, destination, ZR_FALSE);
        } else {
            EZrMirType type = step == 8 ? ZR_MIR_TYPE_I64 : step == 4 ? ZR_MIR_TYPE_I32 : ZR_MIR_TYPE_I8;
            load_mem(e, RAX, source, type);
            store_mem(e, destination, RAX, type);
        }
        source.disp += step;
        destination.disp += step;
        remaining -= step;
    }
}

/* --- Calls and parameters --- */

static const TZrByte SYSV_INTS[6] = {RDI, RSI, RDX, RCX, R8, R9};
static const TZrByte WIN64_INTS[4] = {RCX, RDX, R8, R9};

typedef struct SZrX64ArgumentCursor {
    TZrBool windows;
    TZrUInt32 ints;
    TZrUInt32 floats;
    TZrUInt32 position;
    TZrUInt32 stackSize;
} SZrX64ArgumentCursor;

static void cursor_begin(const SZrMachineEmitter *e, SZrX64ArgumentCursor *cursor) {
    memset(cursor, 0, sizeof(*cursor));
    cursor->windows = (TZrBool)(e->object->target.os == ZR_MACHINE_OS_WINDOWS);
    if (cursor->windows) cursor->stackSize = 32u; /* home space for register arguments */
}

/* Returns the argument register, or none and the offset in the outgoing area. */
static TZrByte cursor_next(SZrX64ArgumentCursor *cursor, EZrMirType type, TZrUInt32 *stackOffset) {
    TZrBool isFloat = (TZrBool)(type == ZR_MIR_TYPE_F64);
    if (cursor->windows) {
        TZrUInt32 position = cursor->position++;
        if (position < 4u) return isFloat ? (TZrByte)position : WIN64_INTS[position];
    } else if (isFloat && cursor->floats < 8u) {
        return (TZrByte)cursor->floats++;
    } else if (!isFloat && cursor->ints < 6u) {
        return SYSV_INTS[cursor->ints++];
    }
    *stackOffset = cursor->stackSize;
    cursor->stackSize += 8u;
    return ZR_MACHINE_NO_REGISTER;
}

static TZrUInt32 outgoing_size(const SZrMachineEmitter *e) {
    TZrUInt32 largest = 0u;
    for (TZrUInt32 i = 0u; i < e->function->instructionCount; ++i) {
        const SZrMirInstruction *ins = &e->function->instructions[i];
        SZrX64ArgumentCursor cursor;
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
    SZrMachineMove ints[8];
    SZrMachineMove floats[8];
    TZrUInt32 intCount = 0u;
    TZrUInt32 floatCount = 0u;
    SZrX64ArgumentCursor cursor;

    cursor_begin(e, &cursor);
    for (TZrUInt32 i = 0u; i < ins->extraCount; ++i) {
        const SZrMirExtra *argument = &e->function->extras[ins->extraStart + i];
        TZrUInt32 offset = 0u;
        TZrByte reg = cursor_next(&cursor, argument->type, &offset);
        if (reg == ZR_MACHINE_NO_REGISTER) {
            if (is_float_reg(e, &argument->operand) && held(e, &argument->operand) != ZR_MACHINE_NO_REGISTER) {
                store_mem(e, mem_at(RSP, offset), held(e, &argument->operand), ZR_MIR_TYPE_F64);
            } else {
                store_mem(e, mem_at(RSP, offset), int_reg(e, &argument->operand, argument->type, RAX),
                          ZR_MIR_TYPE_I64);
            }
        } else if (argument->type == ZR_MIR_TYPE_F64) {
            add_move(e, floats, &floatCount, reg, &argument->operand, argument->type);
        } else {
            add_move(e, ints, &intCount, reg, &argument->operand, argument->type);
        }
    }
    if (ins->a.kind != ZR_MIR_OPERAND_SYMBOL) add_move(e, ints, &intCount, R11, &ins->a, ZR_MIR_TYPE_PTR);
    zr_machine_parallel_moves(e, floats, floatCount, XMM0, move_float);
    zr_machine_parallel_moves(e, ints, intCount, RAX, move_reg);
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
        byte(e, 0xE8u);
        zr_machine_emit_relocation(e, ZR_MACHINE_RELOCATION_X64_CALL, here(e), ins->a.index, -4);
        word32(e, 0u);
    } else {
        op_reg(e, 0u, ZR_FALSE, 0xFFu, 2u, R11);
    }
    if (ins->dst == ZR_MIR_ID_NONE) return;
    if (ins->type == ZR_MIR_TYPE_F64) {
        store_float(e, ins->dst, XMM0);
    } else {
        if (!is_wide(ins->type)) normalize(e, RAX, RAX, ins->type);
        store_int(e, ins->dst, RAX);
    }
}

static void emit_parameters(SZrMachineEmitter *e) {
    const SZrMirFunction *function = e->function;
    SZrMachineMove ints[8];
    SZrMachineMove floats[8];
    TZrUInt32 intCount = 0u;
    TZrUInt32 floatCount = 0u;
    SZrX64ArgumentCursor cursor;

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
            store_mem(e, slot_mem(e, i), reg, type == ZR_MIR_TYPE_F64 ? type : ZR_MIR_TYPE_I64);
            continue;
        }
        move = type == ZR_MIR_TYPE_F64 ? &floats[floatCount++] : &ints[intCount++];
        move->destination = allocated;
        move->source = reg;
    }
    zr_machine_parallel_moves(e, floats, floatCount, XMM0, move_float);
    zr_machine_parallel_moves(e, ints, intCount, RAX, move_reg);

    cursor_begin(e, &cursor);
    for (TZrUInt32 i = 0u; i < function->parameterCount; ++i) {
        EZrMirType type = function->regTypes[i];
        TZrUInt32 offset = 0u;
        if (cursor_next(&cursor, type, &offset) != ZR_MACHINE_NO_REGISTER ||
            e->allocation.ranges[i].useCount == 0u) {
            continue;
        }
        if (type == ZR_MIR_TYPE_F64) {
            TZrByte reg = result_reg(e, i, XMM0);
            load_mem(e, reg, mem_at(RBP, 16 + (TZrInt64)offset), type);
            store_float(e, i, reg);
        } else {
            TZrByte reg = result_reg(e, i, RAX);
            load_mem(e, reg, mem_at(RBP, 16 + (TZrInt64)offset), type);
            store_int(e, i, reg);
        }
    }
}

/* --- Control flow --- */

static void jump(SZrMachineEmitter *e, TZrUInt32 block) {
    byte(e, 0xE9u);
    zr_machine_emit_fixup(e, here(e), block, FIXUP_REL32, 0u);
    word32(e, 0u);
}

static void jump_if(SZrMachineEmitter *e, TZrUInt32 condition, TZrUInt32 block) {
    byte(e, 0x0Fu);
    byte(e, 0x80u + condition);
    zr_machine_emit_fixup(e, here(e), block, FIXUP_REL32, 0u);
    word32(e, 0u);
}

static void emit_branch(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    TZrUInt32 condition = e->pendingCompare;
    TZrUInt32 taken = ins->target0;
    TZrUInt32 other = ins->target1;

    e->pendingCompare = ZR_MIR_ID_NONE;
    if (condition == ZR_MIR_ID_NONE) {
        TZrByte reg = int_reg(e, &ins->a, ZR_MIR_TYPE_I1, RAX);
        op_reg(e, 0u, ZR_FALSE, 0x85u, reg, reg);
        condition = CC_NE;
    }
    if (condition == CC_FLOAT_EQ || condition == CC_FLOAT_NE) {
        TZrUInt32 unequal = condition == CC_FLOAT_EQ ? other : taken;
        jump_if(e, CC_P, unequal);
        jump_if(e, CC_NE, unequal);
        taken = condition == CC_FLOAT_EQ ? taken : other;
        if (taken != e->nextBlock) jump(e, taken);
        return;
    }
    if (taken == e->nextBlock) {
        jump_if(e, condition ^ 1u, other);
    } else {
        jump_if(e, condition, taken);
        if (other != e->nextBlock) jump(e, other);
    }
}

static void emit_switch(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    const SZrMirExtra *cases = &e->function->extras[ins->extraStart];
    TZrUInt64 lowest = 0u;
    TZrUInt32 span = 0u;
    TZrUInt32 table;

    if (!zr_machine_switch_is_dense(e, ins, &lowest, &span)) {
        TZrByte reg = int_reg(e, &ins->a, ins->type, RAX);
        for (TZrUInt32 i = 0u; i < ins->extraCount; ++i) {
            alu(e, ALU_CMP, reg, &cases[i].operand, ins->type);
            jump_if(e, CC_E, cases[i].target);
        }
        if (ins->target0 != e->nextBlock) jump(e, ins->target0);
        return;
    }
    /* Dense: 32-bit offsets relative to a table placed right after the jump. */
    load_int(e, RAX, &ins->a, ins->type);
    if (lowest != 0u) {
        SZrMirOperand bias = ZrCore_MachineIr_Imm((TZrInt64)lowest);
        alu(e, ALU_SUB, RAX, &bias, ins->type);
    }
    op_reg(e, 0u, ZR_TRUE, 0x81u, ALU_CMP, RAX);
    word32(e, span);
    jump_if(e, CC_A, ins->target0);
    opcode(e, 0u, ZR_TRUE, 0x8Du, RCX, 0u, ZR_FALSE); /* lea rcx, [rip + 9] */
    byte(e, 0x0Du);
    word32(e, 9u);
    opcode(e, 0u, ZR_TRUE, 0x63u, RAX, 0u, ZR_FALSE); /* movsxd rax, [rcx + rax * 4] */
    byte(e, 0x04u);
    byte(e, 0x81u);
    op_reg(e, 0u, ZR_TRUE, 0x03u, RAX, RCX);
    op_reg(e, 0u, ZR_FALSE, 0xFFu, 4u, RAX);
    table = here(e);
    zr_machine_emit_jump_table(e, ins, lowest, span, table, FIXUP_TABLE);
}

static void emit_prologue(SZrMachineEmitter *e) {
    SZrMachineUnwind *unwind = &e->object->unwinds[e->functionIndex];
    TZrUInt32 size = e->frame.size;

    byte(e, 0x55u);
    unwind->framePushEnd = here(e) - e->functionStart;
    move_reg(e, RBP, RSP);
    unwind->frameSetEnd = here(e) - e->functionStart;
    if (size >= 4096u) {
        /* Touch each page in order so that the guard page can grow the stack. */
        TZrUInt32 loop;
        load_immediate(e, RAX, size / 4096u);
        move_reg(e, R11, RSP);
        loop = here(e);
        op_reg(e, 0u, ZR_TRUE, 0x81u, ALU_SUB, R11);
        word32(e, 4096u);
        op_mem(e, 0u, ZR_TRUE, 0x85u, R11, mem_at(R11, 0), ZR_FALSE);
        op_reg(e, 0u, ZR_FALSE, 0xFFu, 1u, RAX);
        byte(e, 0x70u + CC_NE);
        byte(e, (loop - (here(e) + 1u)) & 0xFFu);
    }
    if (size != 0u) {
        op_reg(e, 0u, ZR_TRUE, 0x81u, ALU_SUB, RSP);
        word32(e, size);
    }
    unwind->allocationEnd = here(e) - e->functionStart;
    unwind->frameSize = size;
    unwind->savedCount = e->frame.savedCount;
    for (TZrUInt32 i = 0u; i < e->frame.savedCount; ++i) {
        op_mem(e, 0u, ZR_TRUE, 0x89u, e->frame.saved[i], mem_at(RBP, -8 * ((TZrInt64)i + 1)), ZR_FALSE);
        unwind->savedRegisters[i] = e->frame.saved[i];
        unwind->savedEnd[i] = (TZrByte)(here(e) - e->functionStart);
    }
    unwind->prologueSize = here(e) - e->functionStart;
}

static void emit_return(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    if (ins->type == ZR_MIR_TYPE_F64) load_float(e, XMM0, &ins->a);
    else if (ins->type != ZR_MIR_TYPE_VOID) load_int(e, RAX, &ins->a, ins->type);
    for (TZrUInt32 i = 0u; i < e->frame.savedCount; ++i) {
        op_mem(e, 0u, ZR_TRUE, 0x8Bu, e->frame.saved[i], mem_at(RBP, -8 * ((TZrInt64)i + 1)), ZR_FALSE);
    }
    /* The Windows unwinder recognizes exactly this epilogue. */
    if (e->frame.size != 0u) {
        op_reg(e, 0u, ZR_TRUE, 0x81u, ALU_ADD, RSP);
        word32(e, e->frame.size);
    }
    byte(e, 0x5Du);
    byte(e, 0xC3u);
}

static void emit_instruction(SZrMachineEmitter *e, const SZrMirInstruction *ins) {
    switch (ins->opcode) {
        case ZR_MIR_OP_NOP: return;
        case ZR_MIR_OP_MOV:
        case ZR_MIR_OP_ZEXT: {
            if (ins->type == ZR_MIR_TYPE_F64) {
                TZrByte reg = result_reg(e, ins->dst, XMM0);
                load_float(e, reg, &ins->a);
                store_float(e, ins->dst, reg);
            } else {
                TZrByte reg = result_reg(e, ins->dst, RAX);
                load_int(e, reg, &ins->a, ins->opcode == ZR_MIR_OP_ZEXT ? ins->sourceType : ins->type);
                store_int(e, ins->dst, reg);
            }
            return;
        }
        case ZR_MIR_OP_ADD: emit_binary(e, ins, ALU_ADD, ZR_TRUE); return;
        case ZR_MIR_OP_SUB: emit_binary(e, ins, ALU_SUB, ZR_FALSE); return;
        case ZR_MIR_OP_AND: emit_binary(e, ins, ALU_AND, ZR_TRUE); return;
        case ZR_MIR_OP_OR: emit_binary(e, ins, ALU_OR, ZR_TRUE); return;
        case ZR_MIR_OP_XOR: emit_binary(e, ins, ALU_XOR, ZR_TRUE); return;
        case ZR_MIR_OP_MUL:
            load_int(e, RAX, &ins->a, ins->type);
            emit_multiply(e, RAX, &ins->b, ins->type);
            store_int(e, ins->dst, RAX);
            return;
        case ZR_MIR_OP_SDIV:
        case ZR_MIR_OP_UDIV:
        case ZR_MIR_OP_SREM:
        case ZR_MIR_OP_UREM: emit_divide(e, ins); return;
        case ZR_MIR_OP_SHL:
        case ZR_MIR_OP_LSHR:
        case ZR_MIR_OP_ASHR: emit_shift(e, ins); return;
        case ZR_MIR_OP_SADD_OVERFLOW:
        case ZR_MIR_OP_SSUB_OVERFLOW:
        case ZR_MIR_OP_SMUL_OVERFLOW:
        case ZR_MIR_OP_UADD_OVERFLOW:
        case ZR_MIR_OP_USUB_OVERFLOW:
        case ZR_MIR_OP_UMUL_OVERFLOW: emit_overflow(e, ins); return;
        case ZR_MIR_OP_FADD: emit_float_binary(e, ins, 0x0F58u, ZR_TRUE); return;
        case ZR_MIR_OP_FSUB: emit_float_binary(e, ins, 0x0F5Cu, ZR_FALSE); return;
        case ZR_MIR_OP_FMUL: emit_float_binary(e, ins, 0x0F59u, ZR_TRUE); return;
        case ZR_MIR_OP_FDIV: emit_float_binary(e, ins, 0x0F5Eu, ZR_FALSE); return;
        case ZR_MIR_OP_FNEG:
            op_reg(e, 0x66u, ZR_TRUE, 0x0F7Eu, float_reg(e, &ins->a, XMM0), RAX);
            op_reg(e, 0u, ZR_TRUE, 0x0FBAu, 7u, RAX);
            byte(e, 63u);
            op_reg(e, 0x66u, ZR_TRUE, 0x0F6Eu, XMM0, RAX);
            store_float(e, ins->dst, XMM0);
            return;
        case ZR_MIR_OP_ICMP: {
            TZrByte left = int_reg(e, &ins->a, ins->type, RAX);
            alu(e, ALU_CMP, left, &ins->b, ins->type);
            finish_condition(e, ins->dst, int_condition(ins->predicate), RAX);
            return;
        }
        case ZR_MIR_OP_FCMP: emit_float_compare(e, ins); return;
        case ZR_MIR_OP_SELECT: emit_select(e, ins); return;
        case ZR_MIR_OP_SEXT: emit_sign_extend(e, ins); return;
        case ZR_MIR_OP_TRUNC:
            normalize(e, RAX, int_reg(e, &ins->a, ins->sourceType, RAX), ins->type);
            store_int(e, ins->dst, RAX);
            return;
        case ZR_MIR_OP_BITCAST: emit_bitcast(e, ins); return;
        case ZR_MIR_OP_SITOFP:
            int_to_float(e, XMM0, int_reg(e, &ins->a, ins->sourceType, RAX), is_wide(ins->sourceType));
            store_float(e, ins->dst, XMM0);
            return;
        case ZR_MIR_OP_UITOFP: emit_unsigned_to_float(e, ins); return;
        case ZR_MIR_OP_FPTOSI:
            op_reg(e, 0xF2u, is_wide(ins->type), 0x0F2Cu, RAX, float_reg(e, &ins->a, XMM0));
            store_int(e, ins->dst, RAX);
            return;
        case ZR_MIR_OP_FPTOUI: emit_float_to_unsigned(e, ins); return;
        case ZR_MIR_OP_LOAD: {
            SZrX64Mem mem = address(e, &ins->a, ins->offset, RCX);
            if (ins->type == ZR_MIR_TYPE_F64) {
                TZrByte reg = result_reg(e, ins->dst, XMM0);
                load_mem(e, reg, mem, ins->type);
                store_float(e, ins->dst, reg);
            } else {
                TZrByte reg = result_reg(e, ins->dst, RAX);
                load_mem(e, reg, mem, ins->type);
                store_int(e, ins->dst, reg);
            }
            return;
        }
        case ZR_MIR_OP_STORE: emit_store(e, ins); return;
        case ZR_MIR_OP_COPY: emit_copy(e, ins); return;
        case ZR_MIR_OP_CALL: emit_call(e, ins); return;
        case ZR_MIR_OP_BR:
            if (ins->target0 != e->nextBlock) jump(e, ins->target0);
            return;
        case ZR_MIR_OP_CONDBR: emit_branch(e, ins); return;
        case ZR_MIR_OP_SWITCH: emit_switch(e, ins); return;
        case ZR_MIR_OP_RET: emit_return(e, ins); return;
        case ZR_MIR_OP_UNREACHABLE:
            byte(e, 0x0Fu);
            byte(e, 0x0Bu);
            return;
        default:
            zr_machine_emit_fail(e, ZR_MACHINE_INVALID_IR, "unknown opcode");
    }
}

void zr_machine_x64_emit_function(SZrMachineEmitter *e) {
    const SZrMirFunction *function = e->function;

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
    for (TZrUInt32 i = 0u; i < e->fixupCount; ++i) {
        const SZrMachineFixup *fixup = &e->fixups[i];
        TZrUInt32 base = fixup->kind == FIXUP_TABLE ? fixup->base : fixup->offset + 4u;
        zr_machine_buffer_patch(e->text, fixup->offset, e->blockOffsets[fixup->block] - base, 4u);
    }
}
