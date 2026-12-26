#include "backend_aot/backend_aot_c_operand_slots.h"

#include "backend_aot/backend_aot_c_scalar_locals.h"

#include <stdlib.h>
#include <string.h>

#define NO_SLOT UINT32_MAX

typedef enum EZrAotCNumberKind {
    ZR_AOT_C_NUMBER_NONE = 0,
    ZR_AOT_C_NUMBER_BOOL,
    ZR_AOT_C_NUMBER_SIGNED,
    ZR_AOT_C_NUMBER_UNSIGNED,
    ZR_AOT_C_NUMBER_FLOAT,
    ZR_AOT_C_NUMBER_ANY_INTEGER,
    ZR_AOT_C_NUMBER_ANY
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

TZrUInt32 backend_aot_c_fused_load_slots(const TZrInstruction *instruction, TZrUInt32 outSlots[2]) {
    SZrAotCOperandSlots slots;
    TZrUInt32 count = 0u;

    if (operand_slots_decode_fused(instruction, &slots)) {
        if (slots.stackCopySlot != NO_SLOT) {
            outSlots[count++] = slots.stackCopySlot;
        }
        if (slots.constantSlot != NO_SLOT) {
            outSlots[count++] = slots.constantSlot;
        }
    }
    return count;
}

/*
 * Lists the instructions that may read a C local. Without a result kind the emitter keeps the
 * local of the result itself; with one it writes the value slot only.
 */
static TZrBool operand_slots_decode(const TZrInstruction *instruction, SZrAotCOperandSlots *slots) {
    if (operand_slots_decode_fused(instruction, slots)) {
        return ZR_TRUE;
    }
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(NEG_SIGNED):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_SIGNED, ZR_AOT_C_NUMBER_NONE);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED):
        case ZR_INSTRUCTION_ENUM(POW_SIGNED):
            operand_slots_set(slots, instruction, 2u, ZR_AOT_C_NUMBER_SIGNED, ZR_AOT_C_NUMBER_NONE);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_SIGNED, ZR_AOT_C_NUMBER_NONE);
            slots->sources[1] = instruction->instruction.operandExtra;
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_ANY, ZR_AOT_C_NUMBER_NONE);
            slots->sources[0] = instruction->instruction.operandExtra;
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(GET_STACK):
        case ZR_INSTRUCTION_ENUM(SET_STACK):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_ANY, ZR_AOT_C_NUMBER_NONE);
            slots->sources[0] = (TZrUInt32)instruction->instruction.operand.operand2[0];
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(ADD):
        case ZR_INSTRUCTION_ENUM(SUB):
        case ZR_INSTRUCTION_ENUM(MUL):
        case ZR_INSTRUCTION_ENUM(DIV):
        case ZR_INSTRUCTION_ENUM(MOD):
        case ZR_INSTRUCTION_ENUM(POW):
        case ZR_INSTRUCTION_ENUM(POW_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(POW_FLOAT):
        case ZR_INSTRUCTION_ENUM(LOGICAL_AND):
        case ZR_INSTRUCTION_ENUM(LOGICAL_OR):
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
            operand_slots_set(slots, instruction, 2u, ZR_AOT_C_NUMBER_ANY, ZR_AOT_C_NUMBER_NONE);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL):
            operand_slots_set(slots, instruction, 2u, ZR_AOT_C_NUMBER_BOOL, ZR_AOT_C_NUMBER_NONE);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_BOOL, ZR_AOT_C_NUMBER_NONE);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(NEG_FLOAT):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_FLOAT, ZR_AOT_C_NUMBER_NONE);
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(NEG):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
        case ZR_INSTRUCTION_ENUM(TO_BOOL):
        case ZR_INSTRUCTION_ENUM(TO_INT):
        case ZR_INSTRUCTION_ENUM(TO_UINT):
        case ZR_INSTRUCTION_ENUM(TO_FLOAT):
        case ZR_INSTRUCTION_ENUM(FUNCTION_RETURN):
            operand_slots_set(slots, instruction, 1u, ZR_AOT_C_NUMBER_ANY, ZR_AOT_C_NUMBER_NONE);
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
    static const struct {
        EZrAotCNumberKind kind;
        char prefix;
        const char *region;
        const char *type;
        TZrBool (*hasLocal)(const SZrAotExecIrFunction *, TZrUInt32);
        TZrBool (*isCurrent)(const SZrAotExecIrFunction *, TZrUInt32, TZrUInt32);
    } locals[] = {
            {ZR_AOT_C_NUMBER_SIGNED, 's', "nativeInt64", "ZR_VALUE_TYPE_INT64",
             backend_aot_c_scalar_locals_has_i64_slot, backend_aot_c_scalar_locals_i64_written_before},
            {ZR_AOT_C_NUMBER_UNSIGNED, 'u', "nativeUInt64", "ZR_VALUE_TYPE_UINT64",
             backend_aot_c_scalar_locals_has_u64_slot, backend_aot_c_scalar_locals_u64_written_before},
            {ZR_AOT_C_NUMBER_FLOAT, 'f', "nativeDouble", "ZR_VALUE_TYPE_DOUBLE",
             backend_aot_c_scalar_locals_has_f64_slot, backend_aot_c_scalar_locals_f64_written_before},
            {ZR_AOT_C_NUMBER_BOOL, 'b', "nativeBool", "ZR_VALUE_TYPE_BOOL",
             backend_aot_c_scalar_locals_has_bool_slot, backend_aot_c_scalar_locals_bool_value_written_before}};
    TZrUInt32 found = NO_SLOT;

    for (TZrUInt32 index = 0u; index < sizeof(locals) / sizeof(locals[0]); index++) {
        TZrBool wanted = (TZrBool)(locals[index].kind == kind || kind == ZR_AOT_C_NUMBER_ANY ||
                                   (kind == ZR_AOT_C_NUMBER_ANY_INTEGER &&
                                    (locals[index].kind == ZR_AOT_C_NUMBER_SIGNED ||
                                     locals[index].kind == ZR_AOT_C_NUMBER_UNSIGNED)));
        if (!wanted || !locals[index].hasLocal(functionIr, slot) ||
            !locals[index].isCurrent(functionIr, slot, instructionIndex)) {
            continue;
        }
        if (found != NO_SLOT) {
            /* Only the value slot knows which of two kinds the value has. */
            return;
        }
        found = index;
    }
    if (found != NO_SLOT) {
        fprintf(file,
                "    /* zr_aot_operand_slot */\n"
                "    ZR_VALUE_FAST_SET(&frame.slotBase[%u].value, %s, zr_aot_%c%u, %s);\n",
                (unsigned)slot, locals[found].region, locals[found].prefix, (unsigned)slot, locals[found].type);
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

static TZrBool text_refers_to_slot(const char *text, TZrUInt32 slot) {
    char needle[48];

    /* A runtime helper takes the frame and slot numbers. */
    if (text == ZR_NULL || strstr(text, "&frame,") != ZR_NULL) {
        return ZR_TRUE;
    }
    snprintf(needle, sizeof(needle), "slotBase[%u]", (unsigned)slot);
    if (strstr(text, needle) != ZR_NULL) {
        return ZR_TRUE;
    }
    snprintf(needle, sizeof(needle), "slotBase + %u)", (unsigned)slot);
    return (TZrBool)(strstr(text, needle) != ZR_NULL);
}

static void write_operand_slots(FILE *file,
                                const SZrAotExecIrFunction *functionIr,
                                const TZrInstruction *instruction,
                                TZrUInt32 instructionIndex,
                                const char *text) {
    SZrAotCOperandSlots slots;

    if (functionIr == ZR_NULL || !operand_slots_decode(instruction, &slots)) {
        return;
    }
    if (text_refers_to_slot(text, slots.sources[0])) {
        write_slot_from_local(file, functionIr, slots.sourceKind, slots.sources[0], instructionIndex);
    }
    if (slots.sources[1] != NO_SLOT && slots.sources[1] != slots.sources[0] &&
        text_refers_to_slot(text, slots.sources[1])) {
        write_slot_from_local(file, functionIr, slots.sourceKind, slots.sources[1], instructionIndex);
    }
}

FILE *backend_aot_c_instruction_text_begin(SZrAotCInstructionText *text,
                                           FILE *output,
                                           const SZrAotExecIrFunction *functionIr,
                                           const TZrInstruction *instruction,
                                           TZrUInt32 instructionIndex) {
    SZrAotCOperandSlots slots;

    text->output = output;
    text->functionIr = functionIr;
    text->instruction = ZR_NULL;
    text->instructionIndex = instructionIndex;
    if (functionIr == ZR_NULL || !operand_slots_decode(instruction, &slots)) {
        return output;
    }
    if (text->buffer == ZR_NULL) {
        text->buffer = tmpfile();
        if (text->buffer == ZR_NULL) {
            /* Without a buffer the text is unknown, so store every operand. */
            write_operand_slots(output, functionIr, instruction, instructionIndex, ZR_NULL);
            return output;
        }
    }
    rewind(text->buffer);
    text->instruction = instruction;
    return text->buffer;
}

void backend_aot_c_instruction_text_end(SZrAotCInstructionText *text) {
    char *content;
    long length;

    if (text->instruction == ZR_NULL) {
        return;
    }
    length = ftell(text->buffer);
    content = length >= 0 ? (char *)malloc((size_t)length + 1u) : ZR_NULL;
    rewind(text->buffer);
    if (content == ZR_NULL || fread(content, 1u, (size_t)length, text->buffer) != (size_t)length) {
        fprintf(text->output, "#error \"the code of instruction %u could not be buffered\"\n",
                (unsigned)text->instructionIndex);
    } else {
        content[length] = '\0';
        write_operand_slots(text->output, text->functionIr, text->instruction, text->instructionIndex, content);
        fwrite(content, 1u, (size_t)length, text->output);
    }
    free(content);
    text->instruction = ZR_NULL;
}

void backend_aot_c_instruction_text_free(SZrAotCInstructionText *text) {
    if (text->buffer != ZR_NULL) {
        fclose(text->buffer);
        text->buffer = ZR_NULL;
    }
}

void backend_aot_write_c_result_locals(FILE *file,
                                       const SZrAotExecIrFunction *functionIr,
                                       const TZrInstruction *instruction) {
    SZrAotCOperandSlots slots;

    if (functionIr == ZR_NULL || !operand_slots_decode(instruction, &slots)) {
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
    TZrBool readsConstantSlot;

    if (!operand_slots_decode_fused(instruction, &slots)) {
        return;
    }
    /* In v * v the left operand is the constant's own slot, so this instruction reads it. */
    readsConstantSlot = (TZrBool)(slots.constantSlot != NO_SLOT && slots.sources[0] == slots.constantSlot);
    /* A slot that nothing reads again needs no store, which can save the whole frame. */
    if (slots.stackCopySlot != NO_SLOT &&
        !backend_aot_c_scalar_locals_slot_is_unread_after(functionIr, slots.stackCopySlot, instructionIndex)) {
        fprintf(file,
                "    /* zr_aot_fused_stack_slot */\n"
                "    frame.slotBase[%u].value = frame.slotBase[%u].value;\n",
                (unsigned)slots.stackCopySlot, (unsigned)slots.sources[0]);
        write_local_from_slot(file, functionIr, ZR_AOT_C_NUMBER_SIGNED, slots.stackCopySlot);
    }
    if (slots.constantSlot != NO_SLOT && constantIndex < function->constantValueLength &&
        (readsConstantSlot ||
         !backend_aot_c_scalar_locals_slot_is_unread_after(functionIr, slots.constantSlot, instructionIndex))) {
        const SZrTypeValue *constant = &function->constantValueList[constantIndex];
        long long literal = (long long)constant->value.nativeObject.nativeInt64;

        if (readsConstantSlot ||
            !backend_aot_c_scalar_locals_i64_result_can_skip_value_slot(
                    functionIr, slots.constantSlot, instructionIndex)) {
            fprintf(file,
                    "    /* zr_aot_fused_constant_slot */\n"
                    "    ZR_VALUE_FAST_SET(&frame.slotBase[%u].value, nativeInt64, (TZrInt64)%lld, ZR_VALUE_TYPE_INT64);\n",
                    (unsigned)slots.constantSlot, literal);
        }
        if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, slots.constantSlot)) {
            fprintf(file, "    zr_aot_s%u = (TZrInt64)%lld;\n", (unsigned)slots.constantSlot, literal);
        }
    }
}
