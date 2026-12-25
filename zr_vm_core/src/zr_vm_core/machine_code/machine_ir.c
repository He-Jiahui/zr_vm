/* Platform IR construction and structural verification. */
#include "machine_internal.h"

#include <stdio.h>
#include <stdlib.h>

const TZrChar *ZrCore_Machine_StatusName(EZrMachineStatus status) {
    switch (status) {
        case ZR_MACHINE_OK: return "ok";
        case ZR_MACHINE_INVALID_ARGUMENT: return "invalid argument";
        case ZR_MACHINE_OUT_OF_MEMORY: return "out of memory";
        case ZR_MACHINE_INVALID_IR: return "invalid platform IR";
        case ZR_MACHINE_SYNTAX: return "syntax error";
        case ZR_MACHINE_UNSUPPORTED: return "unsupported construct";
        case ZR_MACHINE_UNSUPPORTED_TARGET: return "unsupported target";
        case ZR_MACHINE_RANGE: return "value out of range";
        case ZR_MACHINE_UNRESOLVED_SYMBOL: return "unresolved symbol";
        case ZR_MACHINE_SYSTEM: return "system error";
        default: return "unknown status";
    }
}

EZrMachineStatus zr_machine_fail(SZrMachineDiagnostic *diagnostic, EZrMachineStatus status,
                                 TZrUInt32 function, TZrUInt32 instruction, const TZrChar *message) {
    if (diagnostic != ZR_NULL) {
        memset(diagnostic, 0, sizeof(*diagnostic));
        diagnostic->status = status;
        diagnostic->function = function;
        diagnostic->instruction = instruction;
        snprintf(diagnostic->message, sizeof(diagnostic->message), "%s", message);
    }
    return status;
}

EZrMachineStatus zr_machine_succeed(SZrMachineDiagnostic *diagnostic) {
    return zr_machine_fail(diagnostic, ZR_MACHINE_OK, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE, "");
}

TZrBool zr_machine_reserve(void **items, TZrUInt32 *capacity, TZrUInt32 needed, TZrSize itemSize) {
    TZrUInt32 grown = *capacity == 0u ? 8u : *capacity;
    void *moved;

    if (needed <= *capacity) return ZR_TRUE;
    while (grown < needed) {
        if (grown > UINT32_MAX / 2u) return ZR_FALSE;
        grown *= 2u;
    }
    if ((TZrSize)grown > SIZE_MAX / itemSize) return ZR_FALSE;
    moved = realloc(*items, (TZrSize)grown * itemSize);
    if (moved == ZR_NULL) return ZR_FALSE;
    *items = moved;
    *capacity = grown;
    return ZR_TRUE;
}

static TZrBool buffer_reserve(SZrMachineBuffer *buffer, TZrSize extra) {
    TZrSize capacity = buffer->capacity == 0u ? 256u : buffer->capacity;
    TZrByte *moved;

    if (buffer->outOfMemory) return ZR_FALSE;
    if (extra <= buffer->capacity - buffer->size) return ZR_TRUE;
    while (capacity - buffer->size < extra) {
        if (capacity > SIZE_MAX / 2u) {
            buffer->outOfMemory = ZR_TRUE;
            return ZR_FALSE;
        }
        capacity *= 2u;
    }
    moved = (TZrByte *)realloc(buffer->bytes, capacity);
    if (moved == ZR_NULL) {
        buffer->outOfMemory = ZR_TRUE;
        return ZR_FALSE;
    }
    buffer->bytes = moved;
    buffer->capacity = capacity;
    return ZR_TRUE;
}

void zr_machine_buffer_append(SZrMachineBuffer *buffer, const void *bytes, TZrSize size) {
    if (size == 0u || !buffer_reserve(buffer, size)) return;
    memcpy(buffer->bytes + buffer->size, bytes, size);
    buffer->size += size;
}

void zr_machine_buffer_zero(SZrMachineBuffer *buffer, TZrSize size) {
    if (size == 0u || !buffer_reserve(buffer, size)) return;
    memset(buffer->bytes + buffer->size, 0, size);
    buffer->size += size;
}

void zr_machine_buffer_align(SZrMachineBuffer *buffer, TZrSize align, TZrByte fill) {
    while (!buffer->outOfMemory && buffer->size % align != 0u) {
        zr_machine_buffer_append(buffer, &fill, 1u);
    }
}

/* Every supported target is little endian. */
void zr_machine_buffer_int(SZrMachineBuffer *buffer, TZrUInt64 value, TZrUInt32 size) {
    TZrByte bytes[8];
    for (TZrUInt32 i = 0u; i < size; ++i) bytes[i] = (TZrByte)(value >> (8u * i));
    zr_machine_buffer_append(buffer, bytes, size);
}

void zr_machine_buffer_patch(SZrMachineBuffer *buffer, TZrSize offset, TZrUInt64 value, TZrUInt32 size) {
    if (buffer->outOfMemory || offset + size > buffer->size) return;
    for (TZrUInt32 i = 0u; i < size; ++i) buffer->bytes[offset + i] = (TZrByte)(value >> (8u * i));
}

void zr_machine_buffer_free(SZrMachineBuffer *buffer) {
    free(buffer->bytes);
    memset(buffer, 0, sizeof(*buffer));
}

void ZrCore_MachineIr_Free(SZrMirModule *module) {
    if (module == ZR_NULL) return;
    for (TZrUInt32 i = 0u; i < module->symbolCount; ++i) free(module->symbols[i].name);
    for (TZrUInt32 i = 0u; i < module->functionCount; ++i) {
        SZrMirFunction *function = module->functions[i];
        free(function->regTypes);
        free(function->frameObjects);
        free(function->blocks);
        free(function->blockOrder);
        free(function->instructions);
        free(function->extras);
        free(function);
    }
    for (TZrUInt32 i = 0u; i < module->dataCount; ++i) {
        free(module->data[i].bytes);
        free(module->data[i].relocations);
    }
    free(module->symbols);
    free(module->symbolBuckets);
    free(module->functions);
    free(module->data);
    memset(module, 0, sizeof(*module));
}

static TZrUInt32 symbol_hash(const TZrChar *name) {
    TZrUInt32 hash = 2166136261u;
    for (; *name != '\0'; ++name) hash = (hash ^ (TZrByte)*name) * 16777619u;
    return hash;
}

/* Buckets store index + 1 with linear probing, at most half full. */
static TZrBool symbol_rehash(SZrMirModule *module) {
    TZrUInt32 count = module->symbolBucketCount == 0u ? 64u : module->symbolBucketCount * 2u;
    TZrUInt32 *buckets = (TZrUInt32 *)calloc(count, sizeof(*buckets));

    if (buckets == ZR_NULL) return ZR_FALSE;
    for (TZrUInt32 i = 0u; i < module->symbolCount; ++i) {
        TZrUInt32 slot = symbol_hash(module->symbols[i].name) & (count - 1u);
        while (buckets[slot] != 0u) slot = (slot + 1u) & (count - 1u);
        buckets[slot] = i + 1u;
    }
    free(module->symbolBuckets);
    module->symbolBuckets = buckets;
    module->symbolBucketCount = count;
    return ZR_TRUE;
}

TZrUInt32 ZrCore_MachineIr_Symbol(SZrMirModule *module, const TZrChar *name) {
    TZrUInt32 slot;
    TZrSize length;
    SZrMirSymbol *symbol;
    TZrChar *copy;

    if (module == ZR_NULL || name == ZR_NULL) return ZR_MIR_ID_NONE;
    if ((module->symbolCount + 1u) * 2u > module->symbolBucketCount && !symbol_rehash(module)) {
        module->outOfMemory = ZR_TRUE;
        return ZR_MIR_ID_NONE;
    }
    slot = symbol_hash(name) & (module->symbolBucketCount - 1u);
    while (module->symbolBuckets[slot] != 0u) {
        TZrUInt32 index = module->symbolBuckets[slot] - 1u;
        if (strcmp(module->symbols[index].name, name) == 0) return index;
        slot = (slot + 1u) & (module->symbolBucketCount - 1u);
    }
    length = strlen(name) + 1u;
    copy = (TZrChar *)malloc(length);
    if (copy == ZR_NULL ||
        !zr_machine_reserve((void **)&module->symbols, &module->symbolCapacity,
                            module->symbolCount + 1u, sizeof(*module->symbols))) {
        free(copy);
        module->outOfMemory = ZR_TRUE;
        return ZR_MIR_ID_NONE;
    }
    memcpy(copy, name, length);
    symbol = &module->symbols[module->symbolCount];
    memset(symbol, 0, sizeof(*symbol));
    symbol->name = copy;
    symbol->definition = ZR_MIR_ID_NONE;
    module->symbolBuckets[slot] = ++module->symbolCount;
    return module->symbolCount - 1u;
}

SZrMirFunction *ZrCore_MachineIr_AddFunction(SZrMirModule *module, const TZrChar *name,
                                             TZrBool exported, EZrMirType returnType,
                                             const EZrMirType *parameterTypes,
                                             TZrUInt32 parameterCount) {
    TZrUInt32 symbol = ZrCore_MachineIr_Symbol(module, name);
    SZrMirFunction *function;

    if (symbol == ZR_MIR_ID_NONE || module->symbols[symbol].kind != ZR_MIR_SYMBOL_UNDEFINED) return ZR_NULL;
    function = (SZrMirFunction *)calloc(1u, sizeof(*function));
    if (function == ZR_NULL ||
        !zr_machine_reserve((void **)&module->functions, &module->functionCapacity,
                            module->functionCount + 1u, sizeof(*module->functions))) {
        free(function);
        module->outOfMemory = ZR_TRUE;
        return ZR_NULL;
    }
    function->symbol = symbol;
    function->returnType = returnType;
    for (TZrUInt32 i = 0u; i < parameterCount; ++i) {
        (void)ZrCore_MachineIr_NewReg(function, parameterTypes[i]);
    }
    function->parameterCount = parameterCount;
    module->symbols[symbol].kind = ZR_MIR_SYMBOL_FUNCTION;
    module->symbols[symbol].exported = exported;
    module->symbols[symbol].definition = module->functionCount;
    module->functions[module->functionCount++] = function;
    return function;
}

SZrMirData *ZrCore_MachineIr_AddData(SZrMirModule *module, const TZrChar *name, TZrBool exported,
                                     const TZrByte *bytes, TZrSize size, TZrUInt32 align) {
    TZrUInt32 symbol = ZrCore_MachineIr_Symbol(module, name);
    SZrMirData *data;
    TZrByte *copy;

    if (symbol == ZR_MIR_ID_NONE || module->symbols[symbol].kind != ZR_MIR_SYMBOL_UNDEFINED) return ZR_NULL;
    copy = (TZrByte *)calloc(size == 0u ? 1u : size, 1u);
    if (copy == ZR_NULL ||
        !zr_machine_reserve((void **)&module->data, &module->dataCapacity,
                            module->dataCount + 1u, sizeof(*module->data))) {
        free(copy);
        module->outOfMemory = ZR_TRUE;
        return ZR_NULL;
    }
    if (bytes != ZR_NULL && size != 0u) memcpy(copy, bytes, size);
    data = &module->data[module->dataCount];
    memset(data, 0, sizeof(*data));
    data->symbol = symbol;
    data->bytes = copy;
    data->size = size;
    data->align = align == 0u ? 1u : align;
    module->symbols[symbol].kind = ZR_MIR_SYMBOL_DATA;
    module->symbols[symbol].exported = exported;
    module->symbols[symbol].definition = module->dataCount++;
    return data;
}

TZrBool ZrCore_MachineIr_AddDataRelocation(SZrMirModule *module, SZrMirData *data, TZrUInt32 offset,
                                           TZrUInt32 symbol, TZrInt64 addend) {
    SZrMirDataRelocation *relocation;

    if (!zr_machine_reserve((void **)&data->relocations, &data->relocationCapacity,
                            data->relocationCount + 1u, sizeof(*data->relocations))) {
        module->outOfMemory = ZR_TRUE;
        return ZR_FALSE;
    }
    relocation = &data->relocations[data->relocationCount++];
    relocation->offset = offset;
    relocation->symbol = symbol;
    relocation->addend = addend;
    return ZR_TRUE;
}

TZrUInt32 ZrCore_MachineIr_NewReg(SZrMirFunction *function, EZrMirType type) {
    if (!zr_machine_reserve((void **)&function->regTypes, &function->regCapacity,
                            function->regCount + 1u, sizeof(*function->regTypes))) {
        function->outOfMemory = ZR_TRUE;
        return 0u;
    }
    function->regTypes[function->regCount] = type;
    return function->regCount++;
}

TZrUInt32 ZrCore_MachineIr_NewFrameObject(SZrMirFunction *function, TZrUInt32 size, TZrUInt32 align) {
    if (!zr_machine_reserve((void **)&function->frameObjects, &function->frameObjectCapacity,
                            function->frameObjectCount + 1u, sizeof(*function->frameObjects))) {
        function->outOfMemory = ZR_TRUE;
        return 0u;
    }
    function->frameObjects[function->frameObjectCount].size = size;
    function->frameObjects[function->frameObjectCount].align = align == 0u ? 1u : align;
    return function->frameObjectCount++;
}

TZrUInt32 ZrCore_MachineIr_NewBlock(SZrMirFunction *function) {
    if (!zr_machine_reserve((void **)&function->blocks, &function->blockCapacity,
                            function->blockCount + 1u, sizeof(*function->blocks))) {
        function->outOfMemory = ZR_TRUE;
        return 0u;
    }
    memset(&function->blocks[function->blockCount], 0, sizeof(*function->blocks));
    return function->blockCount++;
}

void ZrCore_MachineIr_BeginBlock(SZrMirFunction *function, TZrUInt32 block) {
    if (function->outOfMemory || block >= function->blockCount || function->blocks[block].placed ||
        !zr_machine_reserve((void **)&function->blockOrder, &function->blockOrderCapacity,
                            function->blockOrderCount + 1u, sizeof(*function->blockOrder))) {
        function->outOfMemory = ZR_TRUE;
        return;
    }
    function->blocks[block].placed = ZR_TRUE;
    function->blocks[block].firstInstruction = function->instructionCount;
    function->blockOrder[function->blockOrderCount++] = block;
}

static SZrMirInstruction *instruction_reset(SZrMirInstruction *ins, EZrMirOpcode opcode, EZrMirType type) {
    memset(ins, 0, sizeof(*ins));
    ins->opcode = opcode;
    ins->type = type;
    ins->dst = ZR_MIR_ID_NONE;
    ins->dst2 = ZR_MIR_ID_NONE;
    ins->target0 = ZR_MIR_ID_NONE;
    ins->target1 = ZR_MIR_ID_NONE;
    return ins;
}

SZrMirInstruction *ZrCore_MachineIr_Append(SZrMirFunction *function, EZrMirOpcode opcode, EZrMirType type) {
    /* Reuse the first element after a failure so callers never test for null; the
     * reserve below guarantees it exists unless the very first allocation failed. */
    static SZrMirInstruction discarded;
    SZrMirInstruction *ins;

    if (!zr_machine_reserve((void **)&function->instructions, &function->instructionCapacity,
                            function->instructionCount + 1u, sizeof(*function->instructions)) ||
        function->blockOrderCount == 0u) {
        function->outOfMemory = ZR_TRUE;
        return function->instructions != ZR_NULL ? instruction_reset(&function->instructions[0], opcode, type)
                                                 : &discarded;
    }
    ins = instruction_reset(&function->instructions[function->instructionCount++], opcode, type);
    ins->extraStart = function->extraCount;
    function->blocks[function->blockOrder[function->blockOrderCount - 1u]].instructionCount++;
    return ins;
}

void ZrCore_MachineIr_AppendExtra(SZrMirFunction *function, SZrMirOperand operand, EZrMirType type,
                                  TZrUInt32 target) {
    SZrMirExtra *extra;

    if (function->instructionCount == 0u ||
        !zr_machine_reserve((void **)&function->extras, &function->extraCapacity,
                            function->extraCount + 1u, sizeof(*function->extras))) {
        function->outOfMemory = ZR_TRUE;
        return;
    }
    extra = &function->extras[function->extraCount++];
    extra->operand = operand;
    extra->type = type;
    extra->target = target;
    function->instructions[function->instructionCount - 1u].extraCount++;
}

static SZrMirOperand make_operand(EZrMirOperandKind kind, TZrUInt32 index, TZrInt64 imm) {
    SZrMirOperand operand;
    operand.kind = kind;
    operand.index = index;
    operand.imm = imm;
    return operand;
}

SZrMirOperand ZrCore_MachineIr_Reg(TZrUInt32 reg) {
    return make_operand(ZR_MIR_OPERAND_REG, reg, 0);
}

SZrMirOperand ZrCore_MachineIr_Imm(TZrInt64 value) {
    return make_operand(ZR_MIR_OPERAND_IMM, 0u, value);
}

SZrMirOperand ZrCore_MachineIr_SymbolAddress(TZrUInt32 symbol) {
    return make_operand(ZR_MIR_OPERAND_SYMBOL, symbol, 0);
}

SZrMirOperand ZrCore_MachineIr_FrameAddress(TZrUInt32 object, TZrInt64 offset) {
    return make_operand(ZR_MIR_OPERAND_FRAME, object, offset);
}

/* --- Verification --- */

static TZrBool is_word(EZrMirType type) {
    return (TZrBool)(type == ZR_MIR_TYPE_I32 || type == ZR_MIR_TYPE_I64 || type == ZR_MIR_TYPE_PTR);
}

static TZrBool same_type(EZrMirType left, EZrMirType right) {
    if (left == ZR_MIR_TYPE_PTR) left = ZR_MIR_TYPE_I64;
    if (right == ZR_MIR_TYPE_PTR) right = ZR_MIR_TYPE_I64;
    return (TZrBool)(left == right);
}

static TZrBool operand_ok(const SZrMirModule *module, const SZrMirFunction *function,
                          const SZrMirOperand *operand, EZrMirType type) {
    switch (operand->kind) {
        case ZR_MIR_OPERAND_REG:
            return (TZrBool)(operand->index < function->regCount &&
                             same_type(function->regTypes[operand->index], type));
        case ZR_MIR_OPERAND_IMM:
            return (TZrBool)(type != ZR_MIR_TYPE_VOID);
        case ZR_MIR_OPERAND_SYMBOL:
            /* The address of an external symbol needs an indirection that only calls get. */
            return (TZrBool)(same_type(type, ZR_MIR_TYPE_PTR) && operand->index < module->symbolCount &&
                             module->symbols[operand->index].kind != ZR_MIR_SYMBOL_UNDEFINED);
        case ZR_MIR_OPERAND_FRAME:
            return (TZrBool)(same_type(type, ZR_MIR_TYPE_PTR) &&
                             operand->index < function->frameObjectCount);
        default:
            return ZR_FALSE;
    }
}

static TZrBool destination_ok(const SZrMirFunction *function, TZrUInt32 reg, EZrMirType type) {
    return (TZrBool)(reg < function->regCount && same_type(function->regTypes[reg], type));
}

static TZrBool target_ok(const SZrMirFunction *function, TZrUInt32 block) {
    return (TZrBool)(block < function->blockCount && function->blocks[block].placed);
}

static TZrBool conversion_ok(const SZrMirInstruction *ins) {
    TZrUInt32 from = ins->sourceType == ZR_MIR_TYPE_I1 ? 0u : zr_mir_type_size(ins->sourceType);
    TZrUInt32 to = ins->type == ZR_MIR_TYPE_I1 ? 0u : zr_mir_type_size(ins->type);
    TZrBool floatFrom = (TZrBool)(ins->sourceType == ZR_MIR_TYPE_F64);
    TZrBool floatTo = (TZrBool)(ins->type == ZR_MIR_TYPE_F64);

    if (ins->sourceType == ZR_MIR_TYPE_VOID || ins->type == ZR_MIR_TYPE_VOID) return ZR_FALSE;
    switch (ins->opcode) {
        case ZR_MIR_OP_ZEXT:
        case ZR_MIR_OP_SEXT: return (TZrBool)(!floatFrom && !floatTo && from < to);
        case ZR_MIR_OP_TRUNC: return (TZrBool)(!floatFrom && !floatTo && from > to);
        case ZR_MIR_OP_BITCAST: return (TZrBool)(from == 8u && to == 8u);
        case ZR_MIR_OP_SITOFP:
            return (TZrBool)(floatTo && (ins->sourceType == ZR_MIR_TYPE_I32 || ins->sourceType == ZR_MIR_TYPE_I64));
        case ZR_MIR_OP_UITOFP: return (TZrBool)(floatTo && !floatFrom);
        default:
            return (TZrBool)(floatFrom && (ins->type == ZR_MIR_TYPE_I32 || ins->type == ZR_MIR_TYPE_I64));
    }
}

static const TZrChar *instruction_error(const SZrMirModule *module, const SZrMirFunction *function,
                                        const SZrMirInstruction *ins) {
#define REQUIRE(condition, message) do { if (!(condition)) return (message); } while (0)
#define OPERAND(field, operandType) \
    REQUIRE(operand_ok(module, function, &ins->field, (operandType)), "operand " #field " has the wrong kind or type")
#define DESTINATION(operandType) \
    REQUIRE(destination_ok(function, ins->dst, (operandType)), "destination has the wrong type")

    if (ins->extraCount != 0u) {
        REQUIRE(ins->opcode == ZR_MIR_OP_CALL || ins->opcode == ZR_MIR_OP_SWITCH, "unexpected extra operands");
        REQUIRE(ins->extraStart <= function->extraCount &&
                ins->extraCount <= function->extraCount - ins->extraStart, "extra operands are out of range");
    }
    switch (ins->opcode) {
        case ZR_MIR_OP_NOP:
        case ZR_MIR_OP_UNREACHABLE:
            return ZR_NULL;
        case ZR_MIR_OP_MOV:
            OPERAND(a, ins->type);
            DESTINATION(ins->type);
            return ZR_NULL;
        case ZR_MIR_OP_AND:
        case ZR_MIR_OP_OR:
        case ZR_MIR_OP_XOR:
            REQUIRE(is_word(ins->type) || ins->type == ZR_MIR_TYPE_I1, "bitwise operation needs I1, I32 or I64");
            OPERAND(a, ins->type);
            OPERAND(b, ins->type);
            DESTINATION(ins->type);
            return ZR_NULL;
        case ZR_MIR_OP_ADD:
        case ZR_MIR_OP_SUB:
        case ZR_MIR_OP_MUL:
        case ZR_MIR_OP_SDIV:
        case ZR_MIR_OP_UDIV:
        case ZR_MIR_OP_SREM:
        case ZR_MIR_OP_UREM:
        case ZR_MIR_OP_SHL:
        case ZR_MIR_OP_LSHR:
        case ZR_MIR_OP_ASHR:
            REQUIRE(is_word(ins->type), "integer operation needs I32 or I64");
            OPERAND(a, ins->type);
            OPERAND(b, ins->type);
            DESTINATION(ins->type);
            return ZR_NULL;
        case ZR_MIR_OP_SADD_OVERFLOW:
        case ZR_MIR_OP_SSUB_OVERFLOW:
        case ZR_MIR_OP_SMUL_OVERFLOW:
        case ZR_MIR_OP_UADD_OVERFLOW:
        case ZR_MIR_OP_USUB_OVERFLOW:
        case ZR_MIR_OP_UMUL_OVERFLOW:
            REQUIRE(ins->type == ZR_MIR_TYPE_I64, "overflow operation needs I64");
            OPERAND(a, ins->type);
            OPERAND(b, ins->type);
            DESTINATION(ins->type);
            REQUIRE(destination_ok(function, ins->dst2, ZR_MIR_TYPE_I1) && ins->dst2 != ins->dst,
                    "overflow destination has the wrong type");
            return ZR_NULL;
        case ZR_MIR_OP_FADD:
        case ZR_MIR_OP_FSUB:
        case ZR_MIR_OP_FMUL:
        case ZR_MIR_OP_FDIV:
            OPERAND(b, ZR_MIR_TYPE_F64);
            /* fall through */
        case ZR_MIR_OP_FNEG:
            REQUIRE(ins->type == ZR_MIR_TYPE_F64, "float operation needs F64");
            OPERAND(a, ZR_MIR_TYPE_F64);
            DESTINATION(ZR_MIR_TYPE_F64);
            return ZR_NULL;
        case ZR_MIR_OP_ICMP:
            REQUIRE(ins->type != ZR_MIR_TYPE_VOID && ins->type != ZR_MIR_TYPE_F64, "integer compare type");
            REQUIRE(ins->predicate <= ZR_MIR_UGE, "integer compare predicate");
            REQUIRE(is_word(ins->type) || ins->predicate < ZR_MIR_SLT || ins->predicate > ZR_MIR_SGE,
                    "signed compare needs I32 or I64");
            OPERAND(a, ins->type);
            OPERAND(b, ins->type);
            DESTINATION(ZR_MIR_TYPE_I1);
            return ZR_NULL;
        case ZR_MIR_OP_FCMP:
            REQUIRE(ins->type == ZR_MIR_TYPE_F64 && ins->predicate >= ZR_MIR_FEQ && ins->predicate <= ZR_MIR_FGE,
                    "float compare predicate");
            OPERAND(a, ZR_MIR_TYPE_F64);
            OPERAND(b, ZR_MIR_TYPE_F64);
            DESTINATION(ZR_MIR_TYPE_I1);
            return ZR_NULL;
        case ZR_MIR_OP_SELECT:
            OPERAND(a, ZR_MIR_TYPE_I1);
            OPERAND(b, ins->type);
            OPERAND(c, ins->type);
            DESTINATION(ins->type);
            return ZR_NULL;
        case ZR_MIR_OP_ZEXT:
        case ZR_MIR_OP_SEXT:
        case ZR_MIR_OP_TRUNC:
        case ZR_MIR_OP_BITCAST:
        case ZR_MIR_OP_SITOFP:
        case ZR_MIR_OP_UITOFP:
        case ZR_MIR_OP_FPTOSI:
        case ZR_MIR_OP_FPTOUI:
            REQUIRE(conversion_ok(ins), "unsupported conversion");
            OPERAND(a, ins->sourceType);
            DESTINATION(ins->type);
            return ZR_NULL;
        case ZR_MIR_OP_LOAD:
            OPERAND(a, ZR_MIR_TYPE_PTR);
            REQUIRE(ins->offset >= INT32_MIN && ins->offset <= INT32_MAX, "memory offset is out of range");
            REQUIRE(ins->type != ZR_MIR_TYPE_VOID, "load needs a value type");
            DESTINATION(ins->type);
            return ZR_NULL;
        case ZR_MIR_OP_STORE:
            OPERAND(b, ZR_MIR_TYPE_PTR);
            REQUIRE(ins->offset >= INT32_MIN && ins->offset <= INT32_MAX, "memory offset is out of range");
            REQUIRE(ins->type != ZR_MIR_TYPE_VOID, "store needs a value type");
            OPERAND(a, ins->type);
            return ZR_NULL;
        case ZR_MIR_OP_COPY:
            OPERAND(a, ZR_MIR_TYPE_PTR);
            OPERAND(b, ZR_MIR_TYPE_PTR);
            REQUIRE(ins->offset >= 0 && ins->offset <= 4096, "inline copy is too large");
            return ZR_NULL;
        case ZR_MIR_OP_CALL:
            REQUIRE((ins->a.kind == ZR_MIR_OPERAND_SYMBOL && ins->a.index < module->symbolCount) ||
                    operand_ok(module, function, &ins->a, ZR_MIR_TYPE_PTR), "call target is invalid");
            if (ins->a.kind == ZR_MIR_OPERAND_SYMBOL) {
                REQUIRE(module->symbols[ins->a.index].kind != ZR_MIR_SYMBOL_DATA, "call target is data");
            }
            for (TZrUInt32 i = 0u; i < ins->extraCount; ++i) {
                const SZrMirExtra *argument = &function->extras[ins->extraStart + i];
                REQUIRE(operand_ok(module, function, &argument->operand, argument->type), "call argument is invalid");
            }
            if (ins->type == ZR_MIR_TYPE_VOID) {
                REQUIRE(ins->dst == ZR_MIR_ID_NONE, "void call has a destination");
            } else if (ins->dst != ZR_MIR_ID_NONE) {
                DESTINATION(ins->type);
            }
            return ZR_NULL;
        case ZR_MIR_OP_BR:
            REQUIRE(target_ok(function, ins->target0), "branch target is invalid");
            return ZR_NULL;
        case ZR_MIR_OP_CONDBR:
            OPERAND(a, ZR_MIR_TYPE_I1);
            REQUIRE(target_ok(function, ins->target0) && target_ok(function, ins->target1), "branch target is invalid");
            return ZR_NULL;
        case ZR_MIR_OP_SWITCH:
            REQUIRE(ins->type == ZR_MIR_TYPE_I32 || ins->type == ZR_MIR_TYPE_I64, "switch needs I32 or I64");
            OPERAND(a, ins->type);
            REQUIRE(target_ok(function, ins->target0), "switch default is invalid");
            for (TZrUInt32 i = 0u; i < ins->extraCount; ++i) {
                const SZrMirExtra *entry = &function->extras[ins->extraStart + i];
                REQUIRE(entry->operand.kind == ZR_MIR_OPERAND_IMM && target_ok(function, entry->target),
                        "switch case is invalid");
            }
            return ZR_NULL;
        case ZR_MIR_OP_RET:
            REQUIRE(ins->type == function->returnType, "return type does not match the function");
            if (ins->type == ZR_MIR_TYPE_VOID) {
                REQUIRE(ins->a.kind == ZR_MIR_OPERAND_NONE, "void return has a value");
            } else {
                OPERAND(a, ins->type);
            }
            return ZR_NULL;
        default:
            return "unknown opcode";
    }
#undef REQUIRE
#undef OPERAND
#undef DESTINATION
}

EZrMachineStatus ZrCore_MachineIr_Verify(const SZrMirModule *module, SZrMachineDiagnostic *diagnostic) {
    if (module == ZR_NULL) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_ARGUMENT, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "module is null");
    }
    if (module->outOfMemory) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                               "module construction ran out of memory");
    }
    for (TZrUInt32 i = 0u; i < module->dataCount; ++i) {
        const SZrMirData *data = &module->data[i];
        if ((data->align & (data->align - 1u)) != 0u || data->align > 16u || data->size > INT32_MAX) {
            return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_IR, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                                   "data size or alignment is invalid");
        }
        for (TZrUInt32 j = 0u; j < data->relocationCount; ++j) {
            const SZrMirDataRelocation *relocation = &data->relocations[j];
            if (relocation->symbol >= module->symbolCount || relocation->offset % 8u != 0u || data->align < 8u ||
                data->size < 8u || relocation->offset > data->size - 8u) {
                return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_IR, ZR_MIR_ID_NONE, ZR_MIR_ID_NONE,
                                       "data relocation is invalid");
            }
        }
    }
    for (TZrUInt32 f = 0u; f < module->functionCount; ++f) {
        const SZrMirFunction *function = module->functions[f];
        SZrMachineLiveRange *ranges = ZR_NULL;
        EZrMachineStatus status;

        if (function->outOfMemory) {
            return zr_machine_fail(diagnostic, ZR_MACHINE_OUT_OF_MEMORY, f, ZR_MIR_ID_NONE,
                                   "function construction failed or ran out of memory");
        }
        if (function->blockOrderCount == 0u) {
            return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_IR, f, ZR_MIR_ID_NONE, "function has no body");
        }
        for (TZrUInt32 i = 0u; i < function->regCount; ++i) {
            if (function->regTypes[i] == ZR_MIR_TYPE_VOID || function->regTypes[i] > ZR_MIR_TYPE_F64) {
                return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_IR, f, ZR_MIR_ID_NONE, "register type is invalid");
            }
        }
        for (TZrUInt32 i = 0u; i < function->frameObjectCount; ++i) {
            TZrUInt32 align = function->frameObjects[i].align;
            if ((align & (align - 1u)) != 0u || align > 16u || function->frameObjects[i].size > (1u << 20)) {
                return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_IR, f, ZR_MIR_ID_NONE, "frame object is invalid");
            }
        }
        for (TZrUInt32 b = 0u; b < function->blockOrderCount; ++b) {
            const SZrMirBlock *block = &function->blocks[function->blockOrder[b]];
            if (block->instructionCount == 0u) {
                return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_IR, f, block->firstInstruction, "block is empty");
            }
            for (TZrUInt32 i = 0u; i < block->instructionCount; ++i) {
                TZrUInt32 index = block->firstInstruction + i;
                const SZrMirInstruction *ins = &function->instructions[index];
                const TZrChar *error = instruction_error(module, function, ins);
                if (error == ZR_NULL &&
                    zr_mir_is_terminator(ins->opcode) != (TZrBool)(i + 1u == block->instructionCount)) {
                    error = "terminator is missing or misplaced";
                }
                if (error != ZR_NULL) return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_IR, f, index, error);
            }
        }
        /* Range construction rejects a register that some path reads before any write. */
        status = zr_machine_live_ranges(function, f, &ranges, diagnostic);
        free(ranges);
        if (status != ZR_MACHINE_OK) return status;
    }
    return zr_machine_succeed(diagnostic);
}
