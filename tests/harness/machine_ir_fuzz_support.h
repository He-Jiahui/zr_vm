#ifndef ZR_VM_TESTS_MACHINE_IR_FUZZ_SUPPORT_H
#define ZR_VM_TESTS_MACHINE_IR_FUZZ_SUPPORT_H

/*
 * Reference evaluator and seeded program generator for the platform IR.
 *
 * The evaluator interprets a verified function directly, so generated machine code
 * can be compared with it on any host.  Programs are deterministic for a seed.
 */

#include "zr_vm_core/machine_code.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef TZrUInt64 (*FZrMirCallHook)(const TZrChar *name, const TZrUInt64 *arguments, TZrUInt32 count);

static double zr_mir_test_double(TZrUInt64 bits) {
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static TZrUInt64 zr_mir_test_bits(double value) {
    TZrUInt64 bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static TZrUInt64 zr_mir_test_mask(EZrMirType type, TZrUInt64 value) {
    switch (type) {
        case ZR_MIR_TYPE_I1: return value & 1u;
        case ZR_MIR_TYPE_I8: return value & 0xFFu;
        case ZR_MIR_TYPE_I16: return value & 0xFFFFu;
        case ZR_MIR_TYPE_I32: return value & 0xFFFFFFFFu;
        default: return value;
    }
}

static TZrInt64 zr_mir_test_signed(EZrMirType type, TZrUInt64 value) {
    switch (type) {
        case ZR_MIR_TYPE_I1: return (value & 1u) != 0u ? -1 : 0;
        case ZR_MIR_TYPE_I8: return (int8_t)value;
        case ZR_MIR_TYPE_I16: return (int16_t)value;
        case ZR_MIR_TYPE_I32: return (int32_t)value;
        default: return (TZrInt64)value;
    }
}

static TZrUInt32 zr_mir_test_size(EZrMirType type) {
    return type == ZR_MIR_TYPE_I32 ? 4u : type == ZR_MIR_TYPE_I16 ? 2u : type <= ZR_MIR_TYPE_I8 ? 1u : 8u;
}

typedef struct SZrMirTestMachine {
    const SZrMirModule *module;
    const SZrMirFunction *function;
    TZrUInt64 *regs;
    TZrByte **objects;
    FZrMirCallHook hook;
} SZrMirTestMachine;

static TZrUInt64 zr_mir_test_read(const SZrMirTestMachine *m, const SZrMirOperand *operand, EZrMirType type) {
    switch (operand->kind) {
        case ZR_MIR_OPERAND_REG: return m->regs[operand->index];
        case ZR_MIR_OPERAND_IMM: return zr_mir_test_mask(type, (TZrUInt64)operand->imm);
        case ZR_MIR_OPERAND_FRAME: return (TZrUInt64)(uintptr_t)(m->objects[operand->index] + operand->imm);
        case ZR_MIR_OPERAND_SYMBOL: {
            const SZrMirData *data = &m->module->data[m->module->symbols[operand->index].definition];
            return (TZrUInt64)(uintptr_t)(data->bytes + operand->imm);
        }
        default: return 0u;
    }
}

static TZrBool zr_mir_test_mul_high(TZrUInt64 a, TZrUInt64 b, TZrBool isSigned) {
    /* True when the 128-bit product does not fit in 64 bits. */
    if (!isSigned) return (TZrBool)(a != 0u && b > UINT64_MAX / a);
    if (a == 0u || b == 0u) return ZR_FALSE;
    if ((a == UINT64_MAX && b == (TZrUInt64)INT64_MIN) || (b == UINT64_MAX && a == (TZrUInt64)INT64_MIN)) return ZR_TRUE;
    return (TZrBool)((TZrInt64)(a * b) / (TZrInt64)b != (TZrInt64)a);
}

static TZrBool zr_mir_test_compare(EZrMirPredicate predicate, EZrMirType type, TZrUInt64 a, TZrUInt64 b) {
    TZrInt64 sa = zr_mir_test_signed(type, a);
    TZrInt64 sb = zr_mir_test_signed(type, b);
    double fa = zr_mir_test_double(a);
    double fb = zr_mir_test_double(b);
    switch (predicate) {
        case ZR_MIR_EQ: return (TZrBool)(a == b);
        case ZR_MIR_NE: return (TZrBool)(a != b);
        case ZR_MIR_SLT: return (TZrBool)(sa < sb);
        case ZR_MIR_SLE: return (TZrBool)(sa <= sb);
        case ZR_MIR_SGT: return (TZrBool)(sa > sb);
        case ZR_MIR_SGE: return (TZrBool)(sa >= sb);
        case ZR_MIR_ULT: return (TZrBool)(a < b);
        case ZR_MIR_ULE: return (TZrBool)(a <= b);
        case ZR_MIR_UGT: return (TZrBool)(a > b);
        case ZR_MIR_UGE: return (TZrBool)(a >= b);
        case ZR_MIR_FEQ: return (TZrBool)(fa == fb);
        case ZR_MIR_FNE: return (TZrBool)(fa != fb);
        case ZR_MIR_FLT: return (TZrBool)(fa < fb);
        case ZR_MIR_FLE: return (TZrBool)(fa <= fb);
        case ZR_MIR_FGT: return (TZrBool)(fa > fb);
        default: return (TZrBool)(fa >= fb);
    }
}

static TZrUInt64 zr_mir_test_binary(const SZrMirInstruction *ins, TZrUInt64 a, TZrUInt64 b) {
    EZrMirType type = ins->type;
    TZrInt64 sa = zr_mir_test_signed(type, a);
    TZrInt64 sb = zr_mir_test_signed(type, b);
    switch (ins->opcode) {
        case ZR_MIR_OP_ADD: return a + b;
        case ZR_MIR_OP_SUB: return a - b;
        case ZR_MIR_OP_MUL: return a * b;
        case ZR_MIR_OP_SDIV: return (TZrUInt64)(sa / sb);
        case ZR_MIR_OP_UDIV: return a / b;
        case ZR_MIR_OP_SREM: return (TZrUInt64)(sa % sb);
        case ZR_MIR_OP_UREM: return a % b;
        case ZR_MIR_OP_AND: return a & b;
        case ZR_MIR_OP_OR: return a | b;
        case ZR_MIR_OP_XOR: return a ^ b;
        case ZR_MIR_OP_SHL: return a << b;
        case ZR_MIR_OP_LSHR: return a >> b;
        case ZR_MIR_OP_ASHR: return (TZrUInt64)(sa >> b);
        case ZR_MIR_OP_FADD: return zr_mir_test_bits(zr_mir_test_double(a) + zr_mir_test_double(b));
        case ZR_MIR_OP_FSUB: return zr_mir_test_bits(zr_mir_test_double(a) - zr_mir_test_double(b));
        case ZR_MIR_OP_FMUL: return zr_mir_test_bits(zr_mir_test_double(a) * zr_mir_test_double(b));
        default: return zr_mir_test_bits(zr_mir_test_double(a) / zr_mir_test_double(b));
    }
}

static TZrUInt64 zr_mir_test_convert(const SZrMirInstruction *ins, TZrUInt64 a) {
    switch (ins->opcode) {
        case ZR_MIR_OP_SEXT: return (TZrUInt64)zr_mir_test_signed(ins->sourceType, a);
        case ZR_MIR_OP_SITOFP: return zr_mir_test_bits((double)zr_mir_test_signed(ins->sourceType, a));
        case ZR_MIR_OP_UITOFP: return zr_mir_test_bits((double)a);
        case ZR_MIR_OP_FPTOSI: return (TZrUInt64)(TZrInt64)zr_mir_test_double(a);
        case ZR_MIR_OP_FPTOUI: return (TZrUInt64)zr_mir_test_double(a);
        default: return a;
    }
}

static void zr_mir_test_overflow(SZrMirTestMachine *m, const SZrMirInstruction *ins, TZrUInt64 a, TZrUInt64 b) {
    TZrUInt64 result;
    TZrBool overflow;
    switch (ins->opcode) {
        case ZR_MIR_OP_SADD_OVERFLOW: result = a + b; overflow = (TZrBool)(((a ^ result) & (b ^ result)) >> 63); break;
        case ZR_MIR_OP_SSUB_OVERFLOW: result = a - b; overflow = (TZrBool)(((a ^ b) & (a ^ result)) >> 63); break;
        case ZR_MIR_OP_SMUL_OVERFLOW: result = a * b; overflow = zr_mir_test_mul_high(a, b, ZR_TRUE); break;
        case ZR_MIR_OP_UADD_OVERFLOW: result = a + b; overflow = (TZrBool)(result < a); break;
        case ZR_MIR_OP_USUB_OVERFLOW: result = a - b; overflow = (TZrBool)(a < b); break;
        default: result = a * b; overflow = zr_mir_test_mul_high(a, b, ZR_FALSE); break;
    }
    m->regs[ins->dst] = result;
    m->regs[ins->dst2] = overflow;
}

/* Runs one verified function.  Only undefined symbols may be called. */
static TZrUInt64 zr_mir_test_run(const SZrMirModule *module, TZrUInt32 functionIndex, const TZrUInt64 *arguments,
                                 FZrMirCallHook hook) {
    SZrMirTestMachine machine;
    const SZrMirFunction *function = module->functions[functionIndex];
    TZrUInt32 pc = function->blocks[function->blockOrder[0]].firstInstruction;
    TZrUInt64 result = 0u;
    TZrBool running = ZR_TRUE;

    machine.module = module;
    machine.function = function;
    machine.hook = hook;
    machine.regs = (TZrUInt64 *)calloc((size_t)function->regCount + 1u, sizeof(TZrUInt64));
    machine.objects = (TZrByte **)calloc((size_t)function->frameObjectCount + 1u, sizeof(TZrByte *));
    if (machine.regs == NULL || machine.objects == NULL) abort();
    for (TZrUInt32 i = 0u; i < function->frameObjectCount; ++i) {
        machine.objects[i] = (TZrByte *)calloc((size_t)function->frameObjects[i].size + 1u, 1u);
        if (machine.objects[i] == NULL) abort();
    }
    for (TZrUInt32 i = 0u; i < function->parameterCount; ++i) {
        machine.regs[i] = zr_mir_test_mask(function->regTypes[i], arguments[i]);
    }
    while (running) {
        const SZrMirInstruction *ins = &function->instructions[pc++];
        TZrUInt32 target = ZR_MIR_ID_NONE;
        TZrUInt64 a = ins->opcode == ZR_MIR_OP_CALL ? 0u
                      : zr_mir_test_read(&machine, &ins->a,
                                         ins->opcode == ZR_MIR_OP_SELECT || ins->opcode == ZR_MIR_OP_CONDBR ? ZR_MIR_TYPE_I1
                                         : ins->sourceType != ZR_MIR_TYPE_VOID                              ? ins->sourceType
                                                                                                            : ins->type);
        switch (ins->opcode) {
            case ZR_MIR_OP_NOP: break;
            case ZR_MIR_OP_MOV: machine.regs[ins->dst] = a; break;
            case ZR_MIR_OP_SADD_OVERFLOW:
            case ZR_MIR_OP_SSUB_OVERFLOW:
            case ZR_MIR_OP_SMUL_OVERFLOW:
            case ZR_MIR_OP_UADD_OVERFLOW:
            case ZR_MIR_OP_USUB_OVERFLOW:
            case ZR_MIR_OP_UMUL_OVERFLOW:
                zr_mir_test_overflow(&machine, ins, a, zr_mir_test_read(&machine, &ins->b, ins->type));
                break;
            case ZR_MIR_OP_FNEG: machine.regs[ins->dst] = a ^ (TZrUInt64)1 << 63; break;
            case ZR_MIR_OP_ICMP:
            case ZR_MIR_OP_FCMP:
                machine.regs[ins->dst] =
                        zr_mir_test_compare(ins->predicate, ins->type, a, zr_mir_test_read(&machine, &ins->b, ins->type));
                break;
            case ZR_MIR_OP_SELECT:
                machine.regs[ins->dst] = zr_mir_test_read(&machine, a != 0u ? &ins->b : &ins->c, ins->type);
                break;
            case ZR_MIR_OP_ZEXT:
            case ZR_MIR_OP_SEXT:
            case ZR_MIR_OP_TRUNC:
            case ZR_MIR_OP_BITCAST:
            case ZR_MIR_OP_SITOFP:
            case ZR_MIR_OP_UITOFP:
            case ZR_MIR_OP_FPTOSI:
            case ZR_MIR_OP_FPTOUI:
                machine.regs[ins->dst] = zr_mir_test_mask(ins->type, zr_mir_test_convert(ins, a));
                break;
            case ZR_MIR_OP_LOAD: {
                TZrUInt64 value = 0u;
                memcpy(&value, (const TZrByte *)(uintptr_t)a + ins->offset, zr_mir_test_size(ins->type));
                machine.regs[ins->dst] = value;
                break;
            }
            case ZR_MIR_OP_STORE:
                memcpy((TZrByte *)(uintptr_t)zr_mir_test_read(&machine, &ins->b, ZR_MIR_TYPE_PTR) + ins->offset, &a,
                       zr_mir_test_size(ins->type));
                break;
            case ZR_MIR_OP_COPY:
                memmove((void *)(uintptr_t)a, (const void *)(uintptr_t)zr_mir_test_read(&machine, &ins->b, ZR_MIR_TYPE_PTR),
                        (size_t)ins->offset);
                break;
            case ZR_MIR_OP_CALL: {
                TZrUInt64 values[32];
                TZrUInt64 returned;
                for (TZrUInt32 i = 0u; i < ins->extraCount && i < 32u; ++i) {
                    const SZrMirExtra *argument = &function->extras[ins->extraStart + i];
                    values[i] = zr_mir_test_read(&machine, &argument->operand, argument->type);
                }
                returned = hook(module->symbols[ins->a.index].name, values, ins->extraCount);
                if (ins->dst != ZR_MIR_ID_NONE) machine.regs[ins->dst] = zr_mir_test_mask(ins->type, returned);
                break;
            }
            case ZR_MIR_OP_BR: target = ins->target0; break;
            case ZR_MIR_OP_CONDBR: target = a != 0u ? ins->target0 : ins->target1; break;
            case ZR_MIR_OP_SWITCH:
                target = ins->target0;
                for (TZrUInt32 i = 0u; i < ins->extraCount; ++i) {
                    const SZrMirExtra *entry = &function->extras[ins->extraStart + i];
                    if (zr_mir_test_mask(ins->type, (TZrUInt64)entry->operand.imm) == a) {
                        target = entry->target;
                        break;
                    }
                }
                break;
            case ZR_MIR_OP_RET:
                result = a;
                running = ZR_FALSE;
                break;
            case ZR_MIR_OP_UNREACHABLE: abort();
            default:
                machine.regs[ins->dst] = zr_mir_test_mask(
                        ins->type, zr_mir_test_binary(ins, a, zr_mir_test_read(&machine, &ins->b, ins->type)));
                break;
        }
        if (target != ZR_MIR_ID_NONE) pc = function->blocks[target].firstInstruction;
    }
    for (TZrUInt32 i = 0u; i < function->frameObjectCount; ++i) free(machine.objects[i]);
    free(machine.objects);
    free(machine.regs);
    return result;
}

/* --- Program generator --- */

enum { ZR_MIR_FUZZ_VALUES = 24 };

typedef struct SZrMirFuzz {
    TZrUInt64 state;
    SZrMirModule *module;
    SZrMirFunction *function;
    TZrUInt32 pool[ZR_MIR_TYPE_F64 + 1][ZR_MIR_FUZZ_VALUES];
    TZrUInt32 poolCount[ZR_MIR_TYPE_F64 + 1];
    TZrUInt32 object;
    TZrUInt32 data;
    TZrUInt32 depth;
} SZrMirFuzz;

static TZrUInt32 zr_mir_fuzz_next(SZrMirFuzz *f, TZrUInt32 limit) {
    f->state ^= f->state << 13;
    f->state ^= f->state >> 7;
    f->state ^= f->state << 17;
    return (TZrUInt32)((f->state >> 24) % limit);
}

static TZrInt64 zr_mir_fuzz_constant(SZrMirFuzz *f) {
    static const TZrInt64 INTERESTING[] = {0, 1, -1, 2, 127, 128, 255, 256, 4095, 4096, 65535, INT32_MAX, INT32_MIN,
                                           4294967295ll, 4294967296ll, INT64_MAX, INT64_MIN, 0x0123456789ABCDEFll};
    if (zr_mir_fuzz_next(f, 3u) != 0u) return INTERESTING[zr_mir_fuzz_next(f, sizeof(INTERESTING) / sizeof(INTERESTING[0]))];
    return (TZrInt64)((TZrUInt64)zr_mir_fuzz_next(f, UINT32_MAX) << 32 | zr_mir_fuzz_next(f, UINT32_MAX));
}

static void zr_mir_fuzz_add(SZrMirFuzz *f, EZrMirType type, TZrUInt32 reg) {
    if (f->poolCount[type] < ZR_MIR_FUZZ_VALUES) f->pool[type][f->poolCount[type]++] = reg;
    else f->pool[type][zr_mir_fuzz_next(f, ZR_MIR_FUZZ_VALUES)] = reg;
}

static SZrMirOperand zr_mir_fuzz_value(SZrMirFuzz *f, EZrMirType type) {
    if (type == ZR_MIR_TYPE_F64 && zr_mir_fuzz_next(f, 5u) == 0u) {
        return ZrCore_MachineIr_Imm((TZrInt64)zr_mir_test_bits((double)zr_mir_fuzz_next(f, 100u) - 50.0));
    }
    if (type != ZR_MIR_TYPE_F64 && zr_mir_fuzz_next(f, 4u) == 0u) return ZrCore_MachineIr_Imm(zr_mir_fuzz_constant(f));
    return ZrCore_MachineIr_Reg(f->pool[type][zr_mir_fuzz_next(f, f->poolCount[type])]);
}

static SZrMirInstruction *zr_mir_fuzz_define(SZrMirFuzz *f, EZrMirOpcode opcode, EZrMirType type, EZrMirType result) {
    TZrUInt32 reg = ZrCore_MachineIr_NewReg(f->function, result);
    SZrMirInstruction *ins = ZrCore_MachineIr_Append(f->function, opcode, type);
    ins->dst = reg;
    return ins;
}

static SZrMirOperand zr_mir_fuzz_emit(SZrMirFuzz *f, EZrMirOpcode opcode, EZrMirType type, SZrMirOperand a,
                                      SZrMirOperand b) {
    SZrMirInstruction *ins = zr_mir_fuzz_define(f, opcode, type, type);
    ins->a = a;
    ins->b = b;
    return ZrCore_MachineIr_Reg(ins->dst);
}

static SZrMirOperand zr_mir_fuzz_convert(SZrMirFuzz *f, EZrMirOpcode opcode, EZrMirType from, EZrMirType to,
                                         SZrMirOperand a) {
    SZrMirInstruction *ins = zr_mir_fuzz_define(f, opcode, to, to);
    ins->sourceType = from;
    ins->a = a;
    return ZrCore_MachineIr_Reg(ins->dst);
}

static void zr_mir_fuzz_arithmetic(SZrMirFuzz *f) {
    static const EZrMirOpcode PLAIN[] = {ZR_MIR_OP_ADD, ZR_MIR_OP_SUB, ZR_MIR_OP_MUL, ZR_MIR_OP_AND, ZR_MIR_OP_OR,
                                         ZR_MIR_OP_XOR};
    static const EZrMirOpcode DIVIDES[] = {ZR_MIR_OP_SDIV, ZR_MIR_OP_UDIV, ZR_MIR_OP_SREM, ZR_MIR_OP_UREM};
    static const EZrMirOpcode SHIFTS[] = {ZR_MIR_OP_SHL, ZR_MIR_OP_LSHR, ZR_MIR_OP_ASHR};
    EZrMirType type = zr_mir_fuzz_next(f, 2u) != 0u ? ZR_MIR_TYPE_I64 : ZR_MIR_TYPE_I32;
    SZrMirOperand a = zr_mir_fuzz_value(f, type);
    SZrMirOperand b = zr_mir_fuzz_value(f, type);
    EZrMirOpcode opcode = PLAIN[zr_mir_fuzz_next(f, 6u)];
    switch (zr_mir_fuzz_next(f, 4u)) {
        case 0:
            /* A divisor in 1..255 avoids zero and MIN / -1. */
            b = zr_mir_fuzz_emit(f, ZR_MIR_OP_AND, type, b, ZrCore_MachineIr_Imm(254));
            b = zr_mir_fuzz_emit(f, ZR_MIR_OP_OR, type, b, ZrCore_MachineIr_Imm(1));
            opcode = DIVIDES[zr_mir_fuzz_next(f, 4u)];
            break;
        case 1:
            if (zr_mir_fuzz_next(f, 2u) != 0u) b = ZrCore_MachineIr_Imm(zr_mir_fuzz_next(f, type == ZR_MIR_TYPE_I64 ? 64u : 32u));
            else b = zr_mir_fuzz_emit(f, ZR_MIR_OP_AND, type, b, ZrCore_MachineIr_Imm(type == ZR_MIR_TYPE_I64 ? 63 : 31));
            opcode = SHIFTS[zr_mir_fuzz_next(f, 3u)];
            break;
        default: break;
    }
    zr_mir_fuzz_add(f, type, zr_mir_fuzz_emit(f, opcode, type, a, b).index);
}

static void zr_mir_fuzz_overflow(SZrMirFuzz *f) {
    EZrMirOpcode opcode = (EZrMirOpcode)(ZR_MIR_OP_SADD_OVERFLOW + zr_mir_fuzz_next(f, 6u));
    SZrMirOperand a = zr_mir_fuzz_value(f, ZR_MIR_TYPE_I64);
    SZrMirOperand b = zr_mir_fuzz_value(f, ZR_MIR_TYPE_I64);
    TZrUInt32 flag = ZrCore_MachineIr_NewReg(f->function, ZR_MIR_TYPE_I1);
    SZrMirInstruction *ins = zr_mir_fuzz_define(f, opcode, ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I64);
    ins->a = a;
    ins->b = b;
    ins->dst2 = flag;
    zr_mir_fuzz_add(f, ZR_MIR_TYPE_I64, ins->dst);
    zr_mir_fuzz_add(f, ZR_MIR_TYPE_I1, flag);
}

static void zr_mir_fuzz_compare(SZrMirFuzz *f) {
    static const EZrMirType TYPES[] = {ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I32, ZR_MIR_TYPE_I8, ZR_MIR_TYPE_F64};
    EZrMirType type = TYPES[zr_mir_fuzz_next(f, 4u)];
    TZrUInt32 predicate = type == ZR_MIR_TYPE_F64 ? (TZrUInt32)ZR_MIR_FEQ + zr_mir_fuzz_next(f, 6u)
                          : type == ZR_MIR_TYPE_I8 ? (zr_mir_fuzz_next(f, 2u) != 0u ? (TZrUInt32)ZR_MIR_ULT + zr_mir_fuzz_next(f, 4u)
                                                                                   : zr_mir_fuzz_next(f, 2u))
                                                   : zr_mir_fuzz_next(f, 10u);
    SZrMirOperand a = zr_mir_fuzz_value(f, type);
    SZrMirOperand b = zr_mir_fuzz_value(f, type);
    SZrMirInstruction *ins =
            zr_mir_fuzz_define(f, type == ZR_MIR_TYPE_F64 ? ZR_MIR_OP_FCMP : ZR_MIR_OP_ICMP, type, ZR_MIR_TYPE_I1);
    ins->predicate = (EZrMirPredicate)predicate;
    ins->a = a;
    ins->b = b;
    zr_mir_fuzz_add(f, ZR_MIR_TYPE_I1, ins->dst);
}

static void zr_mir_fuzz_float(SZrMirFuzz *f) {
    SZrMirOperand a = zr_mir_fuzz_value(f, ZR_MIR_TYPE_F64);
    SZrMirOperand b = zr_mir_fuzz_value(f, ZR_MIR_TYPE_F64);
    SZrMirOperand value;
    SZrMirInstruction *ins;
    TZrUInt32 number;
    if (zr_mir_fuzz_next(f, 5u) == 0u) {
        value = zr_mir_fuzz_emit(f, ZR_MIR_OP_FNEG, ZR_MIR_TYPE_F64, a, ZrCore_MachineIr_Imm(0));
        f->function->instructions[f->function->instructionCount - 1u].b.kind = ZR_MIR_OPERAND_NONE;
    } else {
        value = zr_mir_fuzz_emit(f, (EZrMirOpcode)(ZR_MIR_OP_FADD + zr_mir_fuzz_next(f, 4u)), ZR_MIR_TYPE_F64, a, b);
    }
    /* NaN payloads are not portable, so only ordered results stay in the pool. */
    ins = zr_mir_fuzz_define(f, ZR_MIR_OP_FCMP, ZR_MIR_TYPE_F64, ZR_MIR_TYPE_I1);
    ins->predicate = ZR_MIR_FEQ;
    ins->a = value;
    ins->b = value;
    number = ins->dst;
    ins = zr_mir_fuzz_define(f, ZR_MIR_OP_SELECT, ZR_MIR_TYPE_F64, ZR_MIR_TYPE_F64);
    ins->a = ZrCore_MachineIr_Reg(number);
    ins->b = value;
    ins->c = ZrCore_MachineIr_Imm((TZrInt64)zr_mir_test_bits(1.5));
    zr_mir_fuzz_add(f, ZR_MIR_TYPE_F64, ins->dst);
}

static void zr_mir_fuzz_conversion(SZrMirFuzz *f) {
    static const EZrMirType INTS[] = {ZR_MIR_TYPE_I1, ZR_MIR_TYPE_I8, ZR_MIR_TYPE_I32, ZR_MIR_TYPE_I64};
    TZrUInt32 low = zr_mir_fuzz_next(f, 3u);
    TZrUInt32 high = low + 1u + zr_mir_fuzz_next(f, 3u - low);
    SZrMirOperand value;
    switch (zr_mir_fuzz_next(f, 6u)) {
        case 0:
            value = zr_mir_fuzz_convert(f, ZR_MIR_OP_ZEXT, INTS[low], INTS[high], zr_mir_fuzz_value(f, INTS[low]));
            zr_mir_fuzz_add(f, INTS[high], value.index);
            break;
        case 1:
            value = zr_mir_fuzz_convert(f, ZR_MIR_OP_SEXT, INTS[low], INTS[high], zr_mir_fuzz_value(f, INTS[low]));
            zr_mir_fuzz_add(f, INTS[high], value.index);
            break;
        case 2:
            value = zr_mir_fuzz_convert(f, ZR_MIR_OP_TRUNC, INTS[high], INTS[low], zr_mir_fuzz_value(f, INTS[high]));
            zr_mir_fuzz_add(f, INTS[low], value.index);
            break;
        case 3: {
            EZrMirType from = zr_mir_fuzz_next(f, 2u) != 0u ? ZR_MIR_TYPE_I64 : ZR_MIR_TYPE_I32;
            value = zr_mir_fuzz_convert(f, zr_mir_fuzz_next(f, 2u) != 0u ? ZR_MIR_OP_SITOFP : ZR_MIR_OP_UITOFP, from,
                                        ZR_MIR_TYPE_F64, zr_mir_fuzz_value(f, from));
            zr_mir_fuzz_add(f, ZR_MIR_TYPE_F64, value.index);
            break;
        }
        case 4: {
            /* Keep the integral part representable in both signed and unsigned results. */
            TZrBool wide = (TZrBool)(zr_mir_fuzz_next(f, 2u) != 0u);
            TZrBool isSigned = (TZrBool)(zr_mir_fuzz_next(f, 2u) != 0u);
            EZrMirType to = wide ? ZR_MIR_TYPE_I64 : ZR_MIR_TYPE_I32;
            value = zr_mir_fuzz_value(f, ZR_MIR_TYPE_I64);
            value = zr_mir_fuzz_emit(f, ZR_MIR_OP_LSHR, ZR_MIR_TYPE_I64, value,
                                     ZrCore_MachineIr_Imm(wide ? (isSigned ? 2 : 1) : (isSigned ? 34 : 33)));
            value = zr_mir_fuzz_convert(f, ZR_MIR_OP_UITOFP, ZR_MIR_TYPE_I64, ZR_MIR_TYPE_F64, value);
            value = zr_mir_fuzz_emit(f, ZR_MIR_OP_FMUL, ZR_MIR_TYPE_F64, value,
                                     ZrCore_MachineIr_Imm((TZrInt64)zr_mir_test_bits(isSigned ? -1.75 : 1.75)));
            value = zr_mir_fuzz_convert(f, isSigned ? ZR_MIR_OP_FPTOSI : ZR_MIR_OP_FPTOUI, ZR_MIR_TYPE_F64, to, value);
            zr_mir_fuzz_add(f, to, value.index);
            break;
        }
        default:
            value = zr_mir_fuzz_convert(f, ZR_MIR_OP_BITCAST, ZR_MIR_TYPE_F64, ZR_MIR_TYPE_I64,
                                        zr_mir_fuzz_value(f, ZR_MIR_TYPE_F64));
            zr_mir_fuzz_add(f, ZR_MIR_TYPE_I64, value.index);
            break;
    }
}

static void zr_mir_fuzz_select(SZrMirFuzz *f) {
    static const EZrMirType TYPES[] = {ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I32, ZR_MIR_TYPE_F64, ZR_MIR_TYPE_I8};
    EZrMirType type = TYPES[zr_mir_fuzz_next(f, 4u)];
    SZrMirOperand condition = zr_mir_fuzz_value(f, ZR_MIR_TYPE_I1);
    SZrMirOperand a = zr_mir_fuzz_value(f, type);
    SZrMirOperand b = zr_mir_fuzz_value(f, type);
    SZrMirInstruction *ins = zr_mir_fuzz_define(f, ZR_MIR_OP_SELECT, type, type);
    ins->a = condition;
    ins->b = a;
    ins->c = b;
    zr_mir_fuzz_add(f, type, ins->dst);
}

/* The frame object holds 6000 bytes and the data object 256; both are always readable. */
static void zr_mir_fuzz_memory(SZrMirFuzz *f) {
    static const EZrMirType TYPES[] = {ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I32, ZR_MIR_TYPE_I8, ZR_MIR_TYPE_I1};
    EZrMirType type = TYPES[zr_mir_fuzz_next(f, 4u)];
    TZrInt64 offset = zr_mir_fuzz_next(f, 5900u);
    SZrMirInstruction *ins;
    switch (zr_mir_fuzz_next(f, 5u)) {
        case 0: {
            SZrMirOperand value = zr_mir_fuzz_value(f, type);
            ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_STORE, type);
            ins->a = value;
            ins->b = ZrCore_MachineIr_FrameAddress(f->object, offset);
            ins->offset = zr_mir_fuzz_next(f, 64u);
            break;
        }
        case 1: {
            /* Through a computed pointer with a possibly negative displacement. */
            SZrMirOperand index = zr_mir_fuzz_emit(f, ZR_MIR_OP_AND, ZR_MIR_TYPE_I64,
                                                   zr_mir_fuzz_value(f, ZR_MIR_TYPE_I64), ZrCore_MachineIr_Imm(1023));
            SZrMirOperand pointer = zr_mir_fuzz_emit(f, ZR_MIR_OP_ADD, ZR_MIR_TYPE_PTR,
                                                     ZrCore_MachineIr_FrameAddress(f->object, 512), index);
            /* I1 storage must hold zero or one, so read it as I8. */
            EZrMirType loaded = type == ZR_MIR_TYPE_I1 ? ZR_MIR_TYPE_I8 : type;
            ins = zr_mir_fuzz_define(f, ZR_MIR_OP_LOAD, loaded, loaded);
            ins->a = pointer;
            ins->offset = (TZrInt64)zr_mir_fuzz_next(f, 4900u) - 500;
            zr_mir_fuzz_add(f, loaded, ins->dst);
            break;
        }
        case 2:
            ins = zr_mir_fuzz_define(f, ZR_MIR_OP_LOAD, ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I64);
            ins->a = ZrCore_MachineIr_SymbolAddress(f->data);
            ins->a.imm = zr_mir_fuzz_next(f, 128u);
            ins->offset = zr_mir_fuzz_next(f, 100u);
            zr_mir_fuzz_add(f, ZR_MIR_TYPE_I64, ins->dst);
            break;
        case 3: {
            TZrInt64 size = zr_mir_fuzz_next(f, 200u);
            ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_COPY, ZR_MIR_TYPE_VOID);
            ins->a = ZrCore_MachineIr_FrameAddress(f->object, zr_mir_fuzz_next(f, 2800u));
            ins->b = ZrCore_MachineIr_FrameAddress(f->object, 3000 + (TZrInt64)zr_mir_fuzz_next(f, 2800u));
            ins->offset = size;
            break;
        }
        default: {
            SZrMirOperand value = zr_mir_fuzz_value(f, ZR_MIR_TYPE_F64);
            ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_STORE, ZR_MIR_TYPE_F64);
            ins->a = value;
            ins->b = ZrCore_MachineIr_FrameAddress(f->object, 5992);
            ins = zr_mir_fuzz_define(f, ZR_MIR_OP_LOAD, ZR_MIR_TYPE_F64, ZR_MIR_TYPE_F64);
            ins->a = ZrCore_MachineIr_FrameAddress(f->object, 5992);
            zr_mir_fuzz_add(f, ZR_MIR_TYPE_F64, ins->dst);
            break;
        }
    }
}

/* Signature of the native helper that generated programs call. */
#define ZR_MIR_FUZZ_HELPER_ARGUMENTS 13u
static const EZrMirType ZR_MIR_FUZZ_HELPER_TYPES[ZR_MIR_FUZZ_HELPER_ARGUMENTS] = {
        ZR_MIR_TYPE_I64, ZR_MIR_TYPE_F64, ZR_MIR_TYPE_I32, ZR_MIR_TYPE_I8,  ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I32,
        ZR_MIR_TYPE_F64, ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I8,  ZR_MIR_TYPE_I32, ZR_MIR_TYPE_I64, ZR_MIR_TYPE_F64};

static void zr_mir_fuzz_call(SZrMirFuzz *f) {
    SZrMirOperand arguments[ZR_MIR_FUZZ_HELPER_ARGUMENTS];
    TZrUInt32 helper = ZrCore_MachineIr_Symbol(f->module, "zr_mir_fuzz_helper");
    SZrMirInstruction *ins;
    TZrUInt32 result;
    for (TZrUInt32 i = 0u; i < ZR_MIR_FUZZ_HELPER_ARGUMENTS; ++i) {
        arguments[i] = zr_mir_fuzz_value(f, ZR_MIR_FUZZ_HELPER_TYPES[i]);
    }
    ins = zr_mir_fuzz_define(f, ZR_MIR_OP_CALL, ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I64);
    ins->a = ZrCore_MachineIr_SymbolAddress(helper);
    result = ins->dst;
    for (TZrUInt32 i = 0u; i < ZR_MIR_FUZZ_HELPER_ARGUMENTS; ++i) {
        ZrCore_MachineIr_AppendExtra(f->function, arguments[i], ZR_MIR_FUZZ_HELPER_TYPES[i], ZR_MIR_ID_NONE);
    }
    zr_mir_fuzz_add(f, ZR_MIR_TYPE_I64, result);
}

static void zr_mir_fuzz_body(SZrMirFuzz *f, TZrUInt32 steps);

static void zr_mir_fuzz_jump(SZrMirFuzz *f, TZrUInt32 block) {
    ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_BR, ZR_MIR_TYPE_VOID)->target0 = block;
}

/* Runs a nested body whose values go out of scope, then merges one register. */
static void zr_mir_fuzz_arm(SZrMirFuzz *f, TZrUInt32 block, TZrUInt32 merged, TZrUInt32 join) {
    TZrUInt32 pool[ZR_MIR_TYPE_F64 + 1][ZR_MIR_FUZZ_VALUES];
    TZrUInt32 counts[ZR_MIR_TYPE_F64 + 1];
    SZrMirOperand value;
    SZrMirInstruction *ins;
    memcpy(pool, f->pool, sizeof(pool));
    memcpy(counts, f->poolCount, sizeof(counts));
    ZrCore_MachineIr_BeginBlock(f->function, block);
    zr_mir_fuzz_body(f, 1u + zr_mir_fuzz_next(f, 6u));
    value = zr_mir_fuzz_value(f, ZR_MIR_TYPE_I64);
    ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_MOV, ZR_MIR_TYPE_I64);
    ins->dst = merged;
    ins->a = value;
    zr_mir_fuzz_jump(f, join);
    memcpy(f->pool, pool, sizeof(pool));
    memcpy(f->poolCount, counts, sizeof(counts));
}

static void zr_mir_fuzz_control(SZrMirFuzz *f) {
    TZrUInt32 merged = ZrCore_MachineIr_NewReg(f->function, ZR_MIR_TYPE_I64);
    TZrUInt32 join = ZrCore_MachineIr_NewBlock(f->function);
    SZrMirInstruction *ins;
    if (f->depth >= 3u) return;
    f->depth++;
    switch (zr_mir_fuzz_next(f, 3u)) {
        case 0: {
            TZrUInt32 yes = ZrCore_MachineIr_NewBlock(f->function);
            TZrUInt32 no = ZrCore_MachineIr_NewBlock(f->function);
            SZrMirOperand condition;
            if (zr_mir_fuzz_next(f, 2u) != 0u) {
                /* The flag of the comparison right before the branch gets folded. */
                zr_mir_fuzz_compare(f);
                condition = ZrCore_MachineIr_Reg(f->function->instructions[f->function->instructionCount - 1u].dst);
                f->poolCount[ZR_MIR_TYPE_I1]--;
            } else {
                condition = zr_mir_fuzz_value(f, ZR_MIR_TYPE_I1);
            }
            ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_CONDBR, ZR_MIR_TYPE_VOID);
            ins->a = condition;
            ins->target0 = yes;
            ins->target1 = no;
            if (zr_mir_fuzz_next(f, 2u) != 0u) {
                zr_mir_fuzz_arm(f, yes, merged, join);
                zr_mir_fuzz_arm(f, no, merged, join);
            } else {
                zr_mir_fuzz_arm(f, no, merged, join);
                zr_mir_fuzz_arm(f, yes, merged, join);
            }
            break;
        }
        case 1: {
            TZrUInt32 arms[8];
            TZrUInt32 count = 2u + zr_mir_fuzz_next(f, 6u);
            TZrInt64 stride = zr_mir_fuzz_next(f, 4u) == 0u ? 1000 : 1;
            EZrMirType type = zr_mir_fuzz_next(f, 2u) != 0u ? ZR_MIR_TYPE_I64 : ZR_MIR_TYPE_I32;
            SZrMirOperand value = zr_mir_fuzz_emit(f, ZR_MIR_OP_AND, type, zr_mir_fuzz_value(f, type), ZrCore_MachineIr_Imm(7));
            value = zr_mir_fuzz_emit(f, ZR_MIR_OP_ADD, type, value, ZrCore_MachineIr_Imm(3));
            for (TZrUInt32 i = 0u; i <= count; ++i) arms[i] = ZrCore_MachineIr_NewBlock(f->function);
            ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_SWITCH, type);
            ins->a = value;
            ins->target0 = arms[count];
            for (TZrUInt32 i = 0u; i < count; ++i) {
                ZrCore_MachineIr_AppendExtra(f->function, ZrCore_MachineIr_Imm(3 + (TZrInt64)i * stride), type, arms[i]);
            }
            for (TZrUInt32 i = 0u; i <= count; ++i) zr_mir_fuzz_arm(f, arms[i], merged, join);
            break;
        }
        default: {
            /* Counted loop: merged carries a value around the back edge. */
            TZrUInt32 counter = ZrCore_MachineIr_NewReg(f->function, ZR_MIR_TYPE_I32);
            TZrUInt32 head = ZrCore_MachineIr_NewBlock(f->function);
            TZrUInt32 body = ZrCore_MachineIr_NewBlock(f->function);
            TZrUInt32 latch = ZrCore_MachineIr_NewBlock(f->function);
            TZrUInt32 test = ZrCore_MachineIr_NewReg(f->function, ZR_MIR_TYPE_I1);
            SZrMirOperand initial = zr_mir_fuzz_value(f, ZR_MIR_TYPE_I64);
            ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_MOV, ZR_MIR_TYPE_I64);
            ins->dst = merged;
            ins->a = initial;
            ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_MOV, ZR_MIR_TYPE_I32);
            ins->dst = counter;
            ins->a = ZrCore_MachineIr_Imm(1 + (TZrInt64)zr_mir_fuzz_next(f, 4u));
            zr_mir_fuzz_jump(f, head);
            ZrCore_MachineIr_BeginBlock(f->function, head);
            zr_mir_fuzz_add(f, ZR_MIR_TYPE_I64, merged);
            ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_ICMP, ZR_MIR_TYPE_I32);
            ins->predicate = ZR_MIR_NE;
            ins->dst = test;
            ins->a = ZrCore_MachineIr_Reg(counter);
            ins->b = ZrCore_MachineIr_Imm(0);
            ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_CONDBR, ZR_MIR_TYPE_VOID);
            ins->a = ZrCore_MachineIr_Reg(test);
            ins->target0 = body;
            ins->target1 = join;
            zr_mir_fuzz_arm(f, body, merged, latch);
            ZrCore_MachineIr_BeginBlock(f->function, latch);
            ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_SUB, ZR_MIR_TYPE_I32);
            ins->dst = counter;
            ins->a = ZrCore_MachineIr_Reg(counter);
            ins->b = ZrCore_MachineIr_Imm(1);
            zr_mir_fuzz_jump(f, head);
            break;
        }
    }
    ZrCore_MachineIr_BeginBlock(f->function, join);
    zr_mir_fuzz_add(f, ZR_MIR_TYPE_I64, merged);
    f->depth--;
}

static void zr_mir_fuzz_body(SZrMirFuzz *f, TZrUInt32 steps) {
    for (TZrUInt32 i = 0u; i < steps; ++i) {
        switch (zr_mir_fuzz_next(f, 14u)) {
            case 0:
            case 1:
            case 2: zr_mir_fuzz_arithmetic(f); break;
            case 3: zr_mir_fuzz_overflow(f); break;
            case 4:
            case 5: zr_mir_fuzz_compare(f); break;
            case 6: zr_mir_fuzz_float(f); break;
            case 7:
            case 8: zr_mir_fuzz_conversion(f); break;
            case 9: zr_mir_fuzz_select(f); break;
            case 10:
            case 11: zr_mir_fuzz_memory(f); break;
            case 12: zr_mir_fuzz_call(f); break;
            default: zr_mir_fuzz_control(f); break;
        }
    }
}

#define ZR_MIR_FUZZ_PARAMETERS 11u
static const EZrMirType ZR_MIR_FUZZ_PARAMETER_TYPES[ZR_MIR_FUZZ_PARAMETERS] = {
        ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I32, ZR_MIR_TYPE_F64, ZR_MIR_TYPE_I8, ZR_MIR_TYPE_I64, ZR_MIR_TYPE_F64,
        ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I32, ZR_MIR_TYPE_I8,  ZR_MIR_TYPE_I32, ZR_MIR_TYPE_I64};

/* Adds "name" and returns with every pooled value mixed into the result. */
static void zr_mir_fuzz_function(SZrMirModule *module, const TZrChar *name, TZrUInt64 seed) {
    SZrMirFuzz *f = (SZrMirFuzz *)calloc(1u, sizeof(*f));
    SZrMirOperand sum = ZrCore_MachineIr_Imm(0);
    SZrMirInstruction *ins;
    if (f == NULL) abort();
    f->state = seed * 0x9E3779B97F4A7C15ull + 0x1234567u;
    f->module = module;
    f->data = ZrCore_MachineIr_Symbol(module, "zr_mir_fuzz_data");
    if (module->symbols[f->data].kind == ZR_MIR_SYMBOL_UNDEFINED) {
        TZrByte bytes[256];
        for (TZrUInt32 i = 0u; i < sizeof(bytes); ++i) bytes[i] = (TZrByte)(i * 37u + 11u);
        ZrCore_MachineIr_AddData(module, "zr_mir_fuzz_data", ZR_FALSE, bytes, sizeof(bytes), 8u);
    }
    f->function = ZrCore_MachineIr_AddFunction(module, name, ZR_TRUE, ZR_MIR_TYPE_I64, ZR_MIR_FUZZ_PARAMETER_TYPES,
                                               ZR_MIR_FUZZ_PARAMETERS);
    f->object = ZrCore_MachineIr_NewFrameObject(f->function, 6000u, 16u);
    ZrCore_MachineIr_BeginBlock(f->function, ZrCore_MachineIr_NewBlock(f->function));
    /* Frame memory starts undefined, unlike the evaluator's, so clear it first. */
    for (TZrInt64 offset = 0; offset < 6000; offset += 8) {
        ins = ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_STORE, ZR_MIR_TYPE_I64);
        ins->a = ZrCore_MachineIr_Imm(0);
        ins->b = ZrCore_MachineIr_FrameAddress(f->object, offset);
    }
    for (TZrUInt32 i = 0u; i < ZR_MIR_FUZZ_PARAMETERS; ++i) zr_mir_fuzz_add(f, ZR_MIR_FUZZ_PARAMETER_TYPES[i], i);
    ins = zr_mir_fuzz_define(f, ZR_MIR_OP_ICMP, ZR_MIR_TYPE_I64, ZR_MIR_TYPE_I1);
    ins->a = ZrCore_MachineIr_Reg(0u);
    ins->b = ZrCore_MachineIr_Reg(4u);
    ins->predicate = ZR_MIR_SLT;
    zr_mir_fuzz_add(f, ZR_MIR_TYPE_I1, ins->dst);
    zr_mir_fuzz_body(f, 10u + zr_mir_fuzz_next(f, 50u));
    for (TZrUInt32 type = ZR_MIR_TYPE_I1; type <= ZR_MIR_TYPE_F64; ++type) {
        for (TZrUInt32 i = 0u; i < f->poolCount[type]; ++i) {
            SZrMirOperand value = ZrCore_MachineIr_Reg(f->pool[type][i]);
            if (type == ZR_MIR_TYPE_F64) {
                value = zr_mir_fuzz_convert(f, ZR_MIR_OP_BITCAST, ZR_MIR_TYPE_F64, ZR_MIR_TYPE_I64, value);
            } else if (type != ZR_MIR_TYPE_I64) {
                value = zr_mir_fuzz_convert(f, ZR_MIR_OP_ZEXT, (EZrMirType)type, ZR_MIR_TYPE_I64, value);
            }
            sum = zr_mir_fuzz_emit(f, ZR_MIR_OP_MUL, ZR_MIR_TYPE_I64, sum, ZrCore_MachineIr_Imm(31));
            sum = zr_mir_fuzz_emit(f, ZR_MIR_OP_XOR, ZR_MIR_TYPE_I64, sum, value);
        }
    }
    ZrCore_MachineIr_Append(f->function, ZR_MIR_OP_RET, ZR_MIR_TYPE_I64)->a = sum;
    free(f);
}

/* Native side of the helper call; narrow arguments arrive as the C ABI passes them. */
static TZrInt64 zr_mir_fuzz_helper(TZrInt64 a, double b, TZrUInt32 c, TZrByte d, TZrInt64 e, TZrInt64 f, TZrUInt32 g,
                                   double h, TZrInt64 i, TZrByte j, TZrUInt32 k, TZrInt64 l, double m) {
    TZrUInt64 sum = (TZrUInt64)a;
    sum = sum * 31u ^ zr_mir_test_bits(b);
    sum = sum * 31u ^ c;
    sum = sum * 31u ^ d;
    sum = sum * 31u ^ (TZrUInt64)e;
    sum = sum * 31u ^ (TZrUInt64)f;
    sum = sum * 31u ^ g;
    sum = sum * 31u ^ zr_mir_test_bits(h);
    sum = sum * 31u ^ (TZrUInt64)i;
    sum = sum * 31u ^ j;
    sum = sum * 31u ^ k;
    sum = sum * 31u ^ (TZrUInt64)l;
    sum = sum * 31u ^ zr_mir_test_bits(m);
    return (TZrInt64)sum;
}

static TZrUInt64 zr_mir_fuzz_hook(const TZrChar *name, const TZrUInt64 *v, TZrUInt32 count) {
    (void)name;
    (void)count;
    return (TZrUInt64)zr_mir_fuzz_helper((TZrInt64)v[0], zr_mir_test_double(v[1]), (TZrUInt32)v[2], (TZrByte)v[3],
                                         (TZrInt64)v[4], (TZrInt64)v[5], (TZrUInt32)v[6], zr_mir_test_double(v[7]),
                                         (TZrInt64)v[8], (TZrByte)v[9], (TZrUInt32)v[10], (TZrInt64)v[11],
                                         zr_mir_test_double(v[12]));
}

typedef TZrInt64 (*FZrMirFuzzEntry)(TZrInt64, TZrUInt32, double, TZrByte, TZrInt64, double, TZrInt64, TZrUInt32, TZrByte,
                                    TZrUInt32, TZrInt64);

static TZrUInt64 zr_mir_fuzz_enter(FZrMirFuzzEntry entry, const TZrUInt64 *v) {
    return (TZrUInt64)entry((TZrInt64)v[0], (TZrUInt32)v[1], zr_mir_test_double(v[2]), (TZrByte)v[3], (TZrInt64)v[4],
                            zr_mir_test_double(v[5]), (TZrInt64)v[6], (TZrUInt32)v[7], (TZrByte)v[8], (TZrUInt32)v[9],
                            (TZrInt64)v[10]);
}

static void zr_mir_fuzz_arguments(TZrUInt64 seed, TZrUInt64 *v) {
    TZrUInt64 state = seed * 0xD1B54A32D192ED03ull + 99u;
    for (TZrUInt32 i = 0u; i < ZR_MIR_FUZZ_PARAMETERS; ++i) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        v[i] = ZR_MIR_FUZZ_PARAMETER_TYPES[i] == ZR_MIR_TYPE_F64 ? zr_mir_test_bits((double)(TZrInt64)(state >> 40) - 4e6)
               : (state >> 5 & 3u) == 0u                          ? (state >> 60)
                                                                  : state;
    }
}

#endif /* ZR_VM_TESTS_MACHINE_IR_FUZZ_SUPPORT_H */
