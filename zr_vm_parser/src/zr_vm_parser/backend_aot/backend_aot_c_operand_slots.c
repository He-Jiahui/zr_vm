#include "backend_aot/backend_aot_c_operand_slots.h"

#include "backend_aot/backend_aot_c_scalar_locals.h"

#define NO_SLOT UINT32_MAX

typedef enum EZrAotCNumberKind {
    ZR_AOT_C_NUMBER_NONE = 0,
    ZR_AOT_C_NUMBER_BOOL,
    ZR_AOT_C_NUMBER_SIGNED,
    ZR_AOT_C_NUMBER_UNSIGNED,
    ZR_AOT_C_NUMBER_FLOAT,
    ZR_AOT_C_NUMBER_ANY_INTEGER
} EZrAotCNumberKind;

typedef struct SZrAotCOperandSlots {
    TZrUInt32 sources[2];
    EZrAotCNumberKind sourceKind;
    EZrAotCNumberKind resultKind;
    /* A fused instruction also loads operands into slots that later instructions may read. */
    TZrUInt32 stackCopySlot; /* receives sources[0] */
    TZrUInt32 constantSlot;
} SZrAotCOperandSlots;

static void operand_slots_set(SZrAotCOperandSlots *slots,
                              const TZrInstruction *instruction,
                              TZrUInt32 sourceCount,
                              EZrAotCNumberKind sourceKind,
                              EZrAotCNumberKind resultKind) {
    slots->sources[0] = instruction->instruction.operand.operand1[0];
    slots->sources[1] = sourceCount > 1u ? instruction->instruction.operand.operand1[1] : NO_SLOT;
    slots->sourceKind = sourceKind;
    slots->resultKind = resultKind;
    slots->stackCopySlot = NO_SLOT;
    slots->constantSlot = NO_SLOT;
}

static TZrBool operand_slots_decode_fused(const TZrInstruction *instruction, SZrAotCOperandSlots *slots) {
    const TZrUInt8 *operands = instruction->instruction.operand.operand0;

    operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_SIGNED, ZR_AOT_C_NUMBER_SIGNED);
    slots->sources[0] = operands[0];
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST):
            slots->constantSlot = operands[1];
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST):
            slots->stackCopySlot = operands[1];
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST):
            slots->stackCopySlot = operands[1];
            slots->constantSlot = operands[2];
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST):
            slots->sources[1] = operands[1];
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

/* Lists the instructions whose direct emitters read and write value slots only. */
static TZrBool operand_slots_decode(const TZrInstruction *instruction, SZrAotCOperandSlots *slots) {
    if (operand_slots_decode_fused(instruction, slots)) {
        return ZR_TRUE;
    }
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(NEG_SIGNED):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_SIGNED, ZR_AOT_C_NUMBER_SIGNED);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(DIV_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(MOD_UNSIGNED):
            operand_slots_set(slots, instruction, 2u, ZR_AOT_C_NUMBER_UNSIGNED, ZR_AOT_C_NUMBER_UNSIGNED);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(DIV_UNSIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_UNSIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MOD_UNSIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_UNSIGNED_CONST_PLAIN_DEST):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_UNSIGNED, ZR_AOT_C_NUMBER_UNSIGNED);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(ADD_FLOAT):
        case ZR_INSTRUCTION_ENUM(SUB_FLOAT):
        case ZR_INSTRUCTION_ENUM(MUL_FLOAT):
        case ZR_INSTRUCTION_ENUM(DIV_FLOAT):
        case ZR_INSTRUCTION_ENUM(MOD_FLOAT):
            operand_slots_set(slots, instruction, 2u, ZR_AOT_C_NUMBER_FLOAT, ZR_AOT_C_NUMBER_FLOAT);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(NEG_FLOAT):
        case ZR_INSTRUCTION_ENUM(ADD_FLOAT_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_FLOAT_CONST):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_FLOAT, ZR_AOT_C_NUMBER_FLOAT);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(BITWISE_AND):
        case ZR_INSTRUCTION_ENUM(BITWISE_OR):
        case ZR_INSTRUCTION_ENUM(BITWISE_XOR):
        case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_LEFT):
        case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_RIGHT):
        case ZR_INSTRUCTION_ENUM(SHIFT_LEFT):
        case ZR_INSTRUCTION_ENUM(SHIFT_LEFT_INT):
        case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT):
        case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT_INT):
            operand_slots_set(slots, instruction, 2u, ZR_AOT_C_NUMBER_ANY_INTEGER, ZR_AOT_C_NUMBER_ANY_INTEGER);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(BITWISE_NOT):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_ANY_INTEGER, ZR_AOT_C_NUMBER_ANY_INTEGER);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_SIGNED):
        case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_SIGNED):
        case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_SIGNED):
            operand_slots_set(slots, instruction, 2u, ZR_AOT_C_NUMBER_SIGNED, ZR_AOT_C_NUMBER_BOOL);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_SIGNED_CONST):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_SIGNED, ZR_AOT_C_NUMBER_BOOL);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_UNSIGNED):
            operand_slots_set(slots, instruction, 2u, ZR_AOT_C_NUMBER_UNSIGNED, ZR_AOT_C_NUMBER_BOOL);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_FLOAT):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_FLOAT):
        case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_FLOAT):
        case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_FLOAT):
        case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_FLOAT):
        case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_FLOAT):
            operand_slots_set(slots, instruction, 2u, ZR_AOT_C_NUMBER_FLOAT, ZR_AOT_C_NUMBER_BOOL);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(TO_INT_FLOAT):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_FLOAT, ZR_AOT_C_NUMBER_SIGNED);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(TO_INT_UNSIGNED):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_UNSIGNED, ZR_AOT_C_NUMBER_SIGNED);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(TO_UINT_FLOAT):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_FLOAT, ZR_AOT_C_NUMBER_UNSIGNED);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(TO_UINT_SIGNED):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_SIGNED, ZR_AOT_C_NUMBER_UNSIGNED);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(TO_FLOAT_SIGNED):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_SIGNED, ZR_AOT_C_NUMBER_FLOAT);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(TO_FLOAT_UNSIGNED):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_UNSIGNED, ZR_AOT_C_NUMBER_FLOAT);
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static void write_slot_from_local(FILE *file,
                                  const SZrAotExecIrFunction *functionIr,
                                  EZrAotCNumberKind kind,
                                  TZrUInt32 slot,
                                  TZrUInt32 instructionIndex) {
    const char *region = ZR_NULL;
    const char *type = ZR_NULL;
    char prefix = 0;

    if ((kind == ZR_AOT_C_NUMBER_SIGNED || kind == ZR_AOT_C_NUMBER_ANY_INTEGER) &&
        backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot) &&
        backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex)) {
        region = "nativeInt64";
        type = "ZR_VALUE_TYPE_INT64";
        prefix = 's';
    } else if ((kind == ZR_AOT_C_NUMBER_UNSIGNED || kind == ZR_AOT_C_NUMBER_ANY_INTEGER) &&
               backend_aot_c_scalar_locals_has_u64_slot(functionIr, slot) &&
               backend_aot_c_scalar_locals_u64_written_before(functionIr, slot, instructionIndex)) {
        region = "nativeUInt64";
        type = "ZR_VALUE_TYPE_UINT64";
        prefix = 'u';
    } else if (kind == ZR_AOT_C_NUMBER_FLOAT &&
               backend_aot_c_scalar_locals_has_f64_slot(functionIr, slot) &&
               backend_aot_c_scalar_locals_f64_written_before(functionIr, slot, instructionIndex)) {
        region = "nativeDouble";
        type = "ZR_VALUE_TYPE_DOUBLE";
        prefix = 'f';
    }
    if (region != ZR_NULL) {
        fprintf(file,
                "    /* zr_aot_operand_slot */\n"
                "    ZR_VALUE_FAST_SET(&frame.slotBase[%u].value, %s, zr_aot_%c%u, %s);\n",
                (unsigned)slot, region, prefix, (unsigned)slot, type);
    }
}

static void write_local_from_slot(FILE *file,
                                  const SZrAotExecIrFunction *functionIr,
                                  EZrAotCNumberKind kind,
                                  TZrUInt32 slot) {
    const char *name = ZR_NULL;
    char prefix = 0;

    /* A slot has one integer kind unless different values share it, and then neither local is trusted. */
    if (kind == ZR_AOT_C_NUMBER_ANY_INTEGER) {
        kind = backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot) ? ZR_AOT_C_NUMBER_SIGNED
                                                                          : ZR_AOT_C_NUMBER_UNSIGNED;
    }
    if (kind == ZR_AOT_C_NUMBER_SIGNED && backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot)) {
        name = "SyncSignedIntLocal";
        prefix = 's';
    } else if (kind == ZR_AOT_C_NUMBER_UNSIGNED && backend_aot_c_scalar_locals_has_u64_slot(functionIr, slot)) {
        name = "SyncUnsignedIntLocal";
        prefix = 'u';
    } else if (kind == ZR_AOT_C_NUMBER_FLOAT && backend_aot_c_scalar_locals_has_f64_slot(functionIr, slot)) {
        name = "SyncFloatLocal";
        prefix = 'f';
    } else if (kind == ZR_AOT_C_NUMBER_BOOL && backend_aot_c_scalar_locals_has_bool_slot(functionIr, slot)) {
        name = "SyncBoolLocal";
        prefix = 'b';
    }
    if (name != ZR_NULL) {
        fprintf(file,
                "    ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_%s(state, &frame, %u, &zr_aot_%c%u));\n",
                name, (unsigned)slot, prefix, (unsigned)slot);
    }
}

void backend_aot_write_c_operand_slots(FILE *file,
                                       const SZrAotExecIrFunction *functionIr,
                                       const TZrInstruction *instruction,
                                       TZrUInt32 instructionIndex) {
    SZrAotCOperandSlots slots;

    if (!operand_slots_decode(instruction, &slots)) {
        return;
    }
    write_slot_from_local(file, functionIr, slots.sourceKind, slots.sources[0], instructionIndex);
    if (slots.sources[1] != NO_SLOT && slots.sources[1] != slots.sources[0]) {
        write_slot_from_local(file, functionIr, slots.sourceKind, slots.sources[1], instructionIndex);
    }
}

void backend_aot_write_c_result_locals(FILE *file,
                                       const SZrAotExecIrFunction *functionIr,
                                       const TZrInstruction *instruction) {
    SZrAotCOperandSlots slots;

    if (!operand_slots_decode(instruction, &slots)) {
        return;
    }
    if (slots.stackCopySlot != NO_SLOT) {
        write_local_from_slot(file, functionIr, ZR_AOT_C_NUMBER_SIGNED, slots.stackCopySlot);
    }
    if (slots.constantSlot != NO_SLOT) {
        write_local_from_slot(file, functionIr, ZR_AOT_C_NUMBER_SIGNED, slots.constantSlot);
    }
    write_local_from_slot(file, functionIr, slots.resultKind, instruction->instruction.operandExtra);
}

void backend_aot_write_c_fused_loads(FILE *file,
                                     const SZrAotExecIrFunction *functionIr,
                                     const TZrInstruction *instruction,
                                     TZrUInt32 instructionIndex) {
    const SZrFunction *function = functionIr->function;
    TZrUInt32 constantIndex = instruction->instruction.operand.operand1[1];
    SZrAotCOperandSlots slots;

    if (!operand_slots_decode_fused(instruction, &slots)) {
        return;
    }
    if (slots.stackCopySlot != NO_SLOT) {
        write_slot_from_local(file, functionIr, ZR_AOT_C_NUMBER_SIGNED, slots.sources[0], instructionIndex);
        fprintf(file,
                "    /* zr_aot_fused_stack_slot */\n"
                "    frame.slotBase[%u].value = frame.slotBase[%u].value;\n",
                (unsigned)slots.stackCopySlot, (unsigned)slots.sources[0]);
        write_local_from_slot(file, functionIr, ZR_AOT_C_NUMBER_SIGNED, slots.stackCopySlot);
    }
    if (slots.constantSlot != NO_SLOT && constantIndex < function->constantValueLength) {
        const SZrTypeValue *constant = &function->constantValueList[constantIndex];
        long long literal = (long long)constant->value.nativeObject.nativeInt64;

        fprintf(file,
                "    /* zr_aot_fused_constant_slot */\n"
                "    ZR_VALUE_FAST_SET(&frame.slotBase[%u].value, nativeInt64, (TZrInt64)%lld, ZR_VALUE_TYPE_INT64);\n",
                (unsigned)slots.constantSlot, literal);
        if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, slots.constantSlot)) {
            fprintf(file, "    zr_aot_s%u = (TZrInt64)%lld;\n", (unsigned)slots.constantSlot, literal);
        }
    }
}
