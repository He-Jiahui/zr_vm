/* Writes the platform IR as LLVM assembly, for in-process LLVM users such as the ORC JIT
 * and for ahead-of-time targets that only LLVM supports. */
#include "machine_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct SZrLlvmWriter {
    const SZrMirModule *module;
    const SZrMirFunction *function;
    SZrMachineBuffer *out;
    TZrByte *inMemory;          /* register is assigned more than once */
    TZrUInt32 temporaries;
} SZrLlvmWriter;

static void put(SZrLlvmWriter *w, const TZrChar *format, ...) {
    TZrChar line[256];
    va_list arguments;
    int length;
    va_start(arguments, format);
    length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    /* Names go through put_name, so every formatted piece is short. */
    if (length > 0) zr_machine_buffer_append(w->out, line, (TZrSize)length < sizeof(line) ? (TZrSize)length : sizeof(line) - 1u);
}

static void put_name(SZrLlvmWriter *w, TZrUInt32 symbol) {
    put(w, "@\"");
    for (const TZrChar *c = w->module->symbols[symbol].name; *c != '\0'; ++c) {
        TZrByte value = (TZrByte)*c;
        if (value < 32u || value > 126u || value == '"' || value == '\\') put(w, "\\%02X", (unsigned)value);
        else zr_machine_buffer_append(w->out, c, 1u);
    }
    put(w, "\"");
}

static const TZrChar *type_name(EZrMirType type) {
    static const TZrChar *const NAMES[] = {"void", "i1", "i8", "i16", "i32", "i64", "ptr", "double"};
    return NAMES[type];
}

/* An operand reduced to text that fits on an instruction line. */
typedef struct SZrLlvmValue {
    SZrMirOperand operand;
    TZrUInt32 temporary;        /* used when not none */
    EZrMirType type;
} SZrLlvmValue;

static TZrUInt32 temporary(SZrLlvmWriter *w) {
    put(w, "  %%t%u = ", (unsigned)w->temporaries);
    return w->temporaries++;
}

/* Emits whatever has to run before the instruction that uses the operand. */
static SZrLlvmValue prepare(SZrLlvmWriter *w, const SZrMirOperand *operand, EZrMirType type) {
    SZrLlvmValue value;
    value.operand = *operand;
    value.temporary = ZR_MIR_ID_NONE;
    value.type = type;
    if (operand->kind == ZR_MIR_OPERAND_REG) {
        EZrMirType actual = w->function->regTypes[operand->index];
        if (w->inMemory[operand->index]) {
            value.temporary = temporary(w);
            put(w, "load %s, ptr %%s%u\n", type_name(actual), (unsigned)operand->index);
        }
        if (actual != type) {
            /* Only I64 and PTR may stand in for each other. */
            TZrUInt32 converted = temporary(w);
            put(w, "%s %s %%%c%u to %s\n", type == ZR_MIR_TYPE_PTR ? "inttoptr" : "ptrtoint", type_name(actual),
                value.temporary != ZR_MIR_ID_NONE ? 't' : 'r',
                (unsigned)(value.temporary != ZR_MIR_ID_NONE ? value.temporary : operand->index), type_name(type));
            value.temporary = converted;
        }
    } else if (operand->kind == ZR_MIR_OPERAND_FRAME || operand->kind == ZR_MIR_OPERAND_SYMBOL) {
        TZrUInt32 address = temporary(w);
        put(w, "getelementptr i8, ptr ");
        if (operand->kind == ZR_MIR_OPERAND_FRAME) put(w, "%%f%u", (unsigned)operand->index);
        else put_name(w, operand->index);
        put(w, ", i64 %lld\n", (long long)operand->imm);
        value.temporary = address;
        if (type != ZR_MIR_TYPE_PTR) {
            value.temporary = temporary(w);
            put(w, "ptrtoint ptr %%t%u to %s\n", (unsigned)address, type_name(type));
        }
    }
    return value;
}

static void put_value(SZrLlvmWriter *w, const SZrLlvmValue *value) {
    TZrUInt64 bits = zr_mir_immediate(value->type, value->operand.imm);
    if (value->temporary != ZR_MIR_ID_NONE) {
        put(w, "%%t%u", (unsigned)value->temporary);
    } else if (value->operand.kind == ZR_MIR_OPERAND_REG) {
        put(w, "%%r%u", (unsigned)value->operand.index);
    } else if (value->type == ZR_MIR_TYPE_F64) {
        put(w, "0x%016llX", (unsigned long long)bits);
    } else if (value->type == ZR_MIR_TYPE_PTR) {
        if (bits == 0u) put(w, "null");
        else put(w, "inttoptr (i64 %lld to ptr)", (long long)bits);
    } else if (value->type == ZR_MIR_TYPE_I1) {
        put(w, bits != 0u ? "true" : "false");
    } else if (value->type == ZR_MIR_TYPE_I64) {
        put(w, "%lld", (long long)bits);
    } else {
        put(w, "%llu", (unsigned long long)bits);
    }
}

static void put_typed(SZrLlvmWriter *w, const SZrLlvmValue *value) {
    put(w, "%s ", type_name(value->type));
    put_value(w, value);
}

/* Starts "%name = "; finish_result stores it when the register lives in memory. */
static TZrUInt32 begin_result(SZrLlvmWriter *w, TZrUInt32 reg) {
    if (w->inMemory[reg]) return temporary(w);
    put(w, "  %%r%u = ", (unsigned)reg);
    return ZR_MIR_ID_NONE;
}

static void finish_result(SZrLlvmWriter *w, TZrUInt32 reg, TZrUInt32 result) {
    if (result != ZR_MIR_ID_NONE) {
        put(w, "  store %s %%t%u, ptr %%s%u\n", type_name(w->function->regTypes[reg]), (unsigned)result, (unsigned)reg);
    }
}

/* Assigns a temporary of the given type, converting between I64 and PTR if needed. */
static void assign(SZrLlvmWriter *w, TZrUInt32 reg, TZrUInt32 source, EZrMirType type) {
    EZrMirType actual = w->function->regTypes[reg];
    TZrUInt32 result = begin_result(w, reg);
    if (actual == type) put(w, "bitcast %s %%t%u to %s\n", type_name(type), (unsigned)source, type_name(actual));
    else put(w, "%s %s %%t%u to %s\n", actual == ZR_MIR_TYPE_PTR ? "inttoptr" : "ptrtoint", type_name(type),
             (unsigned)source, type_name(actual));
    finish_result(w, reg, result);
}

/* Names the result directly when its type already matches. */
static TZrUInt32 open_result(SZrLlvmWriter *w, TZrUInt32 reg, EZrMirType type, TZrBool *direct) {
    *direct = (TZrBool)(w->function->regTypes[reg] == type);
    return *direct ? begin_result(w, reg) : temporary(w);
}

static void close_result(SZrLlvmWriter *w, TZrUInt32 reg, EZrMirType type, TZrUInt32 result, TZrBool direct) {
    if (direct) finish_result(w, reg, result);
    else assign(w, reg, result, type);
}

static const TZrChar *binary_name(EZrMirOpcode opcode) {
    switch (opcode) {
        case ZR_MIR_OP_ADD: return "add";
        case ZR_MIR_OP_SUB: return "sub";
        case ZR_MIR_OP_MUL: return "mul";
        case ZR_MIR_OP_SDIV: return "sdiv";
        case ZR_MIR_OP_UDIV: return "udiv";
        case ZR_MIR_OP_SREM: return "srem";
        case ZR_MIR_OP_UREM: return "urem";
        case ZR_MIR_OP_AND: return "and";
        case ZR_MIR_OP_OR: return "or";
        case ZR_MIR_OP_XOR: return "xor";
        case ZR_MIR_OP_SHL: return "shl";
        case ZR_MIR_OP_LSHR: return "lshr";
        case ZR_MIR_OP_ASHR: return "ashr";
        case ZR_MIR_OP_FADD: return "fadd";
        case ZR_MIR_OP_FSUB: return "fsub";
        case ZR_MIR_OP_FMUL: return "fmul";
        default: return "fdiv";
    }
}

static const TZrChar *overflow_name(EZrMirOpcode opcode) {
    switch (opcode) {
        case ZR_MIR_OP_SADD_OVERFLOW: return "sadd";
        case ZR_MIR_OP_SSUB_OVERFLOW: return "ssub";
        case ZR_MIR_OP_SMUL_OVERFLOW: return "smul";
        case ZR_MIR_OP_UADD_OVERFLOW: return "uadd";
        case ZR_MIR_OP_USUB_OVERFLOW: return "usub";
        default: return "umul";
    }
}

static const TZrChar *predicate_name(EZrMirPredicate predicate) {
    static const TZrChar *const NAMES[] = {"eq",  "ne",  "slt", "sle", "sgt", "sge", "ult", "ule",
                                           "ugt", "uge", "oeq", "une", "olt", "ole", "ogt", "oge"};
    return NAMES[predicate];
}

static void write_conversion(SZrLlvmWriter *w, const SZrMirInstruction *ins) {
    /* Pointers take part in arithmetic conversions as their integer value. */
    TZrBool bitcast = (TZrBool)(ins->opcode == ZR_MIR_OP_BITCAST);
    EZrMirType from = ins->sourceType == ZR_MIR_TYPE_PTR ? ZR_MIR_TYPE_I64 : ins->sourceType;
    EZrMirType to = ins->type == ZR_MIR_TYPE_PTR ? ZR_MIR_TYPE_I64 : ins->type;
    SZrLlvmValue source = prepare(w, &ins->a, from);
    const TZrChar *name = "bitcast";
    TZrBool direct;
    TZrUInt32 result = open_result(w, ins->dst, to, &direct);
    if (!bitcast) {
        switch (ins->opcode) {
            case ZR_MIR_OP_ZEXT: name = "zext"; break;
            case ZR_MIR_OP_SEXT: name = "sext"; break;
            case ZR_MIR_OP_TRUNC: name = "trunc"; break;
            case ZR_MIR_OP_SITOFP: name = "sitofp"; break;
            case ZR_MIR_OP_UITOFP: name = "uitofp"; break;
            case ZR_MIR_OP_FPTOSI: name = "fptosi"; break;
            default: name = "fptoui"; break;
        }
    }
    put(w, "%s ", name);
    put_typed(w, &source);
    put(w, " to %s\n", type_name(to));
    close_result(w, ins->dst, to, result, direct);
}

static void write_binary(SZrLlvmWriter *w, const SZrMirInstruction *ins) {
    TZrBool pointerAdd = (TZrBool)(ins->type == ZR_MIR_TYPE_PTR && ins->opcode == ZR_MIR_OP_ADD);
    EZrMirType type = ins->type == ZR_MIR_TYPE_PTR && !pointerAdd ? ZR_MIR_TYPE_I64 : ins->type;
    SZrLlvmValue left = prepare(w, &ins->a, type);
    SZrLlvmValue right = prepare(w, &ins->b, pointerAdd ? ZR_MIR_TYPE_I64 : type);
    TZrBool direct;
    TZrUInt32 result = open_result(w, ins->dst, type, &direct);
    if (pointerAdd) {
        put(w, "getelementptr i8, ");
        put_typed(w, &left);
        put(w, ", ");
        put_typed(w, &right);
    } else {
        put(w, "%s ", binary_name(ins->opcode));
        put_typed(w, &left);
        put(w, ", ");
        put_value(w, &right);
    }
    put(w, "\n");
    close_result(w, ins->dst, type, result, direct);
}

static void write_overflow(SZrLlvmWriter *w, const SZrMirInstruction *ins) {
    SZrLlvmValue left = prepare(w, &ins->a, ZR_MIR_TYPE_I64);
    SZrLlvmValue right = prepare(w, &ins->b, ZR_MIR_TYPE_I64);
    TZrUInt32 pair = temporary(w);
    TZrUInt32 result;
    TZrBool direct;
    put(w, "call { i64, i1 } @llvm.%s.with.overflow.i64(", overflow_name(ins->opcode));
    put_typed(w, &left);
    put(w, ", ");
    put_typed(w, &right);
    put(w, ")\n");
    result = open_result(w, ins->dst, ZR_MIR_TYPE_I64, &direct);
    put(w, "extractvalue { i64, i1 } %%t%u, 0\n", (unsigned)pair);
    close_result(w, ins->dst, ZR_MIR_TYPE_I64, result, direct);
    result = open_result(w, ins->dst2, ZR_MIR_TYPE_I1, &direct);
    put(w, "extractvalue { i64, i1 } %%t%u, 1\n", (unsigned)pair);
    close_result(w, ins->dst2, ZR_MIR_TYPE_I1, result, direct);
}

/* Address of a load or store, with its constant offset applied. */
static SZrLlvmValue prepare_address(SZrLlvmWriter *w, const SZrMirOperand *base, TZrInt64 offset) {
    SZrLlvmValue address = prepare(w, base, ZR_MIR_TYPE_PTR);
    if (offset != 0) {
        TZrUInt32 moved = temporary(w);
        put(w, "getelementptr i8, ");
        put_typed(w, &address);
        put(w, ", i64 %lld\n", (long long)offset);
        address.temporary = moved;
    }
    return address;
}

/* The C ABI on several targets expects narrow integers to be extended. */
static void put_abi_type(SZrLlvmWriter *w, EZrMirType type, TZrBool isReturn) {
    TZrBool narrow = (TZrBool)(type == ZR_MIR_TYPE_I1 || type == ZR_MIR_TYPE_I8 || type == ZR_MIR_TYPE_I16);
    if (isReturn) put(w, "%s%s", narrow ? "zeroext " : "", type_name(type));
    else put(w, "%s%s", type_name(type), narrow ? " zeroext" : "");
}

static void write_call(SZrLlvmWriter *w, const SZrMirInstruction *ins) {
    SZrLlvmValue *arguments = (SZrLlvmValue *)calloc((TZrSize)ins->extraCount + 1u, sizeof(*arguments));
    SZrLlvmValue callee;
    TZrUInt32 result = ZR_MIR_ID_NONE;
    TZrBool direct = ZR_TRUE;

    if (arguments == ZR_NULL) {
        w->out->outOfMemory = ZR_TRUE;
        return;
    }
    memset(&callee, 0, sizeof(callee));
    for (TZrUInt32 i = 0u; i < ins->extraCount; ++i) {
        const SZrMirExtra *argument = &w->function->extras[ins->extraStart + i];
        arguments[i] = prepare(w, &argument->operand, argument->type);
    }
    if (ins->a.kind != ZR_MIR_OPERAND_SYMBOL) callee = prepare(w, &ins->a, ZR_MIR_TYPE_PTR);
    if (ins->dst != ZR_MIR_ID_NONE) result = open_result(w, ins->dst, ins->type, &direct);
    else put(w, "  ");
    put(w, "call ");
    put_abi_type(w, ins->type, ZR_TRUE);
    put(w, " ");
    if (ins->a.kind == ZR_MIR_OPERAND_SYMBOL) put_name(w, ins->a.index);
    else put_value(w, &callee);
    put(w, "(");
    for (TZrUInt32 i = 0u; i < ins->extraCount; ++i) {
        if (i != 0u) put(w, ", ");
        put_abi_type(w, arguments[i].type, ZR_FALSE);
        put(w, " ");
        put_value(w, &arguments[i]);
    }
    put(w, ")\n");
    if (ins->dst != ZR_MIR_ID_NONE) close_result(w, ins->dst, ins->type, result, direct);
    free(arguments);
}

static void write_instruction(SZrLlvmWriter *w, const SZrMirInstruction *ins) {
    SZrLlvmValue a;
    SZrLlvmValue b;
    SZrLlvmValue c;
    TZrUInt32 result;
    TZrBool direct;

    switch (ins->opcode) {
        case ZR_MIR_OP_NOP: return;
        case ZR_MIR_OP_MOV:
            a = prepare(w, &ins->a, w->function->regTypes[ins->dst]);
            result = begin_result(w, ins->dst);
            put(w, "bitcast ");
            put_typed(w, &a);
            put(w, " to %s\n", type_name(a.type));
            finish_result(w, ins->dst, result);
            return;
        case ZR_MIR_OP_SADD_OVERFLOW:
        case ZR_MIR_OP_SSUB_OVERFLOW:
        case ZR_MIR_OP_SMUL_OVERFLOW:
        case ZR_MIR_OP_UADD_OVERFLOW:
        case ZR_MIR_OP_USUB_OVERFLOW:
        case ZR_MIR_OP_UMUL_OVERFLOW: write_overflow(w, ins); return;
        case ZR_MIR_OP_FNEG:
            a = prepare(w, &ins->a, ins->type);
            result = begin_result(w, ins->dst);
            put(w, "fneg ");
            put_typed(w, &a);
            put(w, "\n");
            finish_result(w, ins->dst, result);
            return;
        case ZR_MIR_OP_ICMP:
        case ZR_MIR_OP_FCMP:
            a = prepare(w, &ins->a, ins->type);
            b = prepare(w, &ins->b, ins->type);
            result = begin_result(w, ins->dst);
            put(w, "%s %s ", ins->opcode == ZR_MIR_OP_ICMP ? "icmp" : "fcmp", predicate_name(ins->predicate));
            put_typed(w, &a);
            put(w, ", ");
            put_value(w, &b);
            put(w, "\n");
            finish_result(w, ins->dst, result);
            return;
        case ZR_MIR_OP_SELECT:
            a = prepare(w, &ins->a, ZR_MIR_TYPE_I1);
            b = prepare(w, &ins->b, ins->type);
            c = prepare(w, &ins->c, ins->type);
            result = open_result(w, ins->dst, ins->type, &direct);
            put(w, "select ");
            put_typed(w, &a);
            put(w, ", ");
            put_typed(w, &b);
            put(w, ", ");
            put_typed(w, &c);
            put(w, "\n");
            close_result(w, ins->dst, ins->type, result, direct);
            return;
        case ZR_MIR_OP_ZEXT:
        case ZR_MIR_OP_SEXT:
        case ZR_MIR_OP_TRUNC:
        case ZR_MIR_OP_BITCAST:
        case ZR_MIR_OP_SITOFP:
        case ZR_MIR_OP_UITOFP:
        case ZR_MIR_OP_FPTOSI:
        case ZR_MIR_OP_FPTOUI: write_conversion(w, ins); return;
        case ZR_MIR_OP_LOAD:
            a = prepare_address(w, &ins->a, ins->offset);
            result = open_result(w, ins->dst, ins->type, &direct);
            put(w, "load %s, ", type_name(ins->type));
            put_typed(w, &a);
            put(w, ", align 1\n"); /* producers do not promise alignment */
            close_result(w, ins->dst, ins->type, result, direct);
            return;
        case ZR_MIR_OP_STORE:
            a = prepare(w, &ins->a, ins->type);
            b = prepare_address(w, &ins->b, ins->offset);
            put(w, "  store ");
            put_typed(w, &a);
            put(w, ", ");
            put_typed(w, &b);
            put(w, ", align 1\n");
            return;
        case ZR_MIR_OP_COPY:
            a = prepare(w, &ins->a, ZR_MIR_TYPE_PTR);
            b = prepare(w, &ins->b, ZR_MIR_TYPE_PTR);
            put(w, "  call void @llvm.memcpy.p0.p0.i64(");
            put_typed(w, &a);
            put(w, ", ");
            put_typed(w, &b);
            put(w, ", i64 %lld, i1 false)\n", (long long)ins->offset);
            return;
        case ZR_MIR_OP_CALL: write_call(w, ins); return;
        case ZR_MIR_OP_BR: put(w, "  br label %%b%u\n", (unsigned)ins->target0); return;
        case ZR_MIR_OP_CONDBR:
            a = prepare(w, &ins->a, ZR_MIR_TYPE_I1);
            put(w, "  br ");
            put_typed(w, &a);
            put(w, ", label %%b%u, label %%b%u\n", (unsigned)ins->target0, (unsigned)ins->target1);
            return;
        case ZR_MIR_OP_SWITCH:
            a = prepare(w, &ins->a, ins->type);
            put(w, "  switch ");
            put_typed(w, &a);
            put(w, ", label %%b%u [\n", (unsigned)ins->target0);
            for (TZrUInt32 i = 0u; i < ins->extraCount; ++i) {
                const SZrMirExtra *entry = &w->function->extras[ins->extraStart + i];
                TZrUInt64 bits = zr_mir_immediate(ins->type, entry->operand.imm);
                TZrBool repeated = ZR_FALSE;
                /* LLVM rejects duplicate cases; the first one wins here as well. */
                for (TZrUInt32 k = 0u; k < i && !repeated; ++k) {
                    repeated = (TZrBool)(zr_mir_immediate(ins->type,
                                                          w->function->extras[ins->extraStart + k].operand.imm) == bits);
                }
                if (repeated) continue;
                put(w, "    %s %lld, label %%b%u\n", type_name(ins->type), (long long)bits, (unsigned)entry->target);
            }
            put(w, "  ]\n");
            return;
        case ZR_MIR_OP_RET:
            if (ins->type == ZR_MIR_TYPE_VOID) {
                put(w, "  ret void\n");
                return;
            }
            a = prepare(w, &ins->a, ins->type);
            put(w, "  ret ");
            put_typed(w, &a);
            put(w, "\n");
            return;
        case ZR_MIR_OP_UNREACHABLE: put(w, "  unreachable\n"); return;
        default: write_binary(w, ins); return;
    }
}

static TZrBool write_function(SZrLlvmWriter *w, const SZrMirFunction *function) {
    const SZrMirSymbol *symbol = &w->module->symbols[function->symbol];
    TZrByte *definitions = (TZrByte *)calloc((TZrSize)function->regCount + 1u, 1u);

    if (definitions == ZR_NULL) return ZR_FALSE;
    /* A register written once is an SSA value; the verifier proved that the write
     * comes first on every path.  Others live in stack memory for mem2reg. */
    for (TZrUInt32 i = 0u; i < function->parameterCount; ++i) definitions[i] = 1u;
    for (TZrUInt32 i = 0u; i < function->instructionCount; ++i) {
        const SZrMirInstruction *ins = &function->instructions[i];
        if (ins->dst != ZR_MIR_ID_NONE && definitions[ins->dst] < 2u) definitions[ins->dst]++;
        if (ins->dst2 != ZR_MIR_ID_NONE && definitions[ins->dst2] < 2u) definitions[ins->dst2]++;
    }
    for (TZrUInt32 i = 0u; i < function->regCount; ++i) definitions[i] = definitions[i] > 1u ? 1u : 0u;
    w->function = function;
    w->inMemory = definitions;
    w->temporaries = 0u;

    put(w, "\ndefine %s", symbol->exported ? "" : "internal ");
    put_abi_type(w, function->returnType, ZR_TRUE);
    put(w, " ");
    put_name(w, function->symbol);
    put(w, "(");
    for (TZrUInt32 i = 0u; i < function->parameterCount; ++i) {
        if (i != 0u) put(w, ", ");
        put_abi_type(w, function->regTypes[i], ZR_FALSE);
        put(w, " %%%c%u", definitions[i] ? 'p' : 'r', (unsigned)i);
    }
    put(w, ") {\nentry:\n");
    for (TZrUInt32 i = 0u; i < function->frameObjectCount; ++i) {
        put(w, "  %%f%u = alloca [%u x i8], align %u\n", (unsigned)i, (unsigned)function->frameObjects[i].size,
            (unsigned)function->frameObjects[i].align);
    }
    for (TZrUInt32 i = 0u; i < function->regCount; ++i) {
        if (!definitions[i]) continue;
        put(w, "  %%s%u = alloca %s\n", (unsigned)i, type_name(function->regTypes[i]));
        if (i < function->parameterCount) {
            put(w, "  store %s %%p%u, ptr %%s%u\n", type_name(function->regTypes[i]), (unsigned)i, (unsigned)i);
        }
    }
    put(w, "  br label %%b%u\n", (unsigned)function->blockOrder[0]);
    for (TZrUInt32 b = 0u; b < function->blockOrderCount; ++b) {
        const SZrMirBlock *block = &function->blocks[function->blockOrder[b]];
        put(w, "b%u:\n", (unsigned)function->blockOrder[b]);
        for (TZrUInt32 i = 0u; i < block->instructionCount; ++i) {
            write_instruction(w, &function->instructions[block->firstInstruction + i]);
        }
    }
    put(w, "}\n");
    free(definitions);
    return ZR_TRUE;
}

static int compare_relocations(const void *left, const void *right) {
    TZrUInt32 a = ((const SZrMirDataRelocation *)left)->offset;
    TZrUInt32 b = ((const SZrMirDataRelocation *)right)->offset;
    return a < b ? -1 : a > b;
}

/* Packed structure of byte runs and pointers, in offset order. */
static TZrBool write_data(SZrLlvmWriter *w, const SZrMirData *data) {
    SZrMirDataRelocation *relocations =
            (SZrMirDataRelocation *)malloc(((TZrSize)data->relocationCount + 1u) * sizeof(*relocations));
    if (relocations == ZR_NULL) return ZR_FALSE;
    if (data->relocationCount != 0u) {
        memcpy(relocations, data->relocations, (TZrSize)data->relocationCount * sizeof(*relocations));
        qsort(relocations, data->relocationCount, sizeof(*relocations), compare_relocations);
    }
    put_name(w, data->symbol);
    put(w, " = %sconstant ", w->module->symbols[data->symbol].exported ? "" : "internal ");
    for (TZrUInt32 pass = 0u; pass < 2u; ++pass) {
        TZrSize at = 0u;
        put(w, "<{ ");
        for (TZrUInt32 r = 0u; r <= data->relocationCount; ++r) {
            TZrSize next = r < data->relocationCount ? relocations[r].offset : data->size;
            put(w, "[%llu x i8]", (unsigned long long)(next - at));
            if (pass == 1u) {
                put(w, " c\"");
                for (; at < next; ++at) put(w, "\\%02X", (unsigned)data->bytes[at]);
                put(w, "\"");
            }
            if (r < data->relocationCount) {
                put(w, ", ptr");
                if (pass == 1u) {
                    put(w, " getelementptr (i8, ptr ");
                    put_name(w, relocations[r].symbol);
                    put(w, ", i64 %lld)", (long long)relocations[r].addend);
                }
                put(w, ", ");
                next += 8u;
            }
            at = next;
        }
        put(w, " }>%s", pass == 0u ? " " : "");
    }
    put(w, ", align %u\n", (unsigned)data->align);
    free(relocations);
    return ZR_TRUE;
}

/* A declaration must agree with its calls, so it copies the first call's signature. */
static TZrBool write_declarations(SZrLlvmWriter *w) {
    TZrByte *declared = (TZrByte *)calloc((TZrSize)w->module->symbolCount + 1u, 1u);
    if (declared == ZR_NULL) return ZR_FALSE;
    for (TZrUInt32 f = 0u; f < w->module->functionCount; ++f) {
        const SZrMirFunction *function = w->module->functions[f];
        for (TZrUInt32 i = 0u; i < function->instructionCount; ++i) {
            const SZrMirInstruction *ins = &function->instructions[i];
            if (ins->opcode != ZR_MIR_OP_CALL || ins->a.kind != ZR_MIR_OPERAND_SYMBOL || declared[ins->a.index] ||
                w->module->symbols[ins->a.index].kind != ZR_MIR_SYMBOL_UNDEFINED) {
                continue;
            }
            declared[ins->a.index] = 1u;
            put(w, "declare ");
            put_abi_type(w, ins->type, ZR_TRUE);
            put(w, " ");
            put_name(w, ins->a.index);
            put(w, "(");
            for (TZrUInt32 a = 0u; a < ins->extraCount; ++a) {
                if (a != 0u) put(w, ", ");
                put_abi_type(w, function->extras[ins->extraStart + a].type, ZR_FALSE);
            }
            put(w, ")\n");
        }
    }
    for (TZrUInt32 i = 0u; i < w->module->symbolCount; ++i) {
        if (w->module->symbols[i].kind != ZR_MIR_SYMBOL_UNDEFINED || declared[i]) continue;
        put(w, "declare void ");
        put_name(w, i);
        put(w, "()\n");
    }
    for (TZrUInt32 o = ZR_MIR_OP_SADD_OVERFLOW; o <= ZR_MIR_OP_UMUL_OVERFLOW; ++o) {
        put(w, "declare { i64, i1 } @llvm.%s.with.overflow.i64(i64, i64)\n", overflow_name((EZrMirOpcode)o));
    }
    put(w, "declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)\n");
    free(declared);
    return ZR_TRUE;
}

EZrMachineStatus ZrCore_MachineIr_WriteLlvm(const SZrMirModule *module, const TZrChar *targetTriple, TZrChar **text,
                                            TZrSize *length, SZrMachineDiagnostic *diagnostic) {
    SZrMachineBuffer out;
    SZrLlvmWriter writer;
    EZrMachineStatus status;
    TZrBool ok;

    if (text == ZR_NULL) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_ARGUMENT, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "output is required");
    }
    *text = ZR_NULL;
    if (length != ZR_NULL) *length = 0u;
    if (targetTriple != ZR_NULL && (strlen(targetTriple) > 128u || strpbrk(targetTriple, "\"\\\n") != ZR_NULL)) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_ARGUMENT, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "target triple is not valid");
    }
    status = ZrCore_MachineIr_Verify(module, diagnostic);
    if (status != ZR_MACHINE_OK) return status;
    memset(&out, 0, sizeof(out));
    memset(&writer, 0, sizeof(writer));
    writer.module = module;
    writer.out = &out;
    if (targetTriple != ZR_NULL) put(&writer, "target triple = \"%s\"\n", targetTriple);
    ok = write_declarations(&writer);
    for (TZrUInt32 i = 0u; i < module->dataCount && ok; ++i) ok = write_data(&writer, &module->data[i]);
    for (TZrUInt32 i = 0u; i < module->functionCount && ok; ++i) ok = write_function(&writer, module->functions[i]);
    zr_machine_buffer_zero(&out, 1u);
    if (!ok || out.outOfMemory) {
        zr_machine_buffer_free(&out);
        return zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "LLVM text ran out of memory");
    }
    *text = (TZrChar *)out.bytes;
    if (length != ZR_NULL) *length = out.size - 1u;
    return zr_machine_succeed(diagnostic);
}
