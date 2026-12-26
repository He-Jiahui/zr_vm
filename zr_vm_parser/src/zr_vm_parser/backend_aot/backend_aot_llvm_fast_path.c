/* Straight-line code for common operations on plain values.
 *
 * Each sequence comes before the full step of its instruction. It first makes
 * sure that no observer wants every instruction, then checks its operands, and
 * only then writes. Any other case branches to the full step, which publishes
 * the instruction and runs the checked lowering from the start. A fast path
 * therefore never raises, allocates or releases anything, and it calls nothing
 * but the scalar version of a function, which has no effects either. */
#include "backend_aot/backend_aot_llvm_fast_path.h"

#include <inttypes.h>
#include <stddef.h>
#include <string.h>

#include "backend_aot/backend_aot_llvm_scalar_function.h"
#include "zr_vm_core/call_info.h"
#include "zr_vm_core/debug.h"
#include "zr_vm_core/function.h"

#define FRAME_CALL_INFO_FIELD 2u
#define FRAME_FUNCTION_STATES_FIELD 20u

enum {
    FIELD_TYPE = 0,
    FIELD_VALUE,
    FIELD_IS_GC,
    FIELD_IS_NATIVE,
    FIELD_OWNERSHIP,
    FIELD_OWNERSHIP_CONTROL,
    FIELD_OWNERSHIP_WEAK
};

/* The call window is reread on every use, so a moved stack needs no refresh. */
typedef char ZrAotFastPathFunctionBaseIsFirst[offsetof(SZrCallInfo, functionBase) == 0u ? 1 : -1];
typedef char ZrAotFastPathSignalIsWord[sizeof(TZrDebugSignal) == 4u ? 1 : -1];

typedef struct SZrFastPath {
    const SZrAotLlvmLoweringContext *context;
    const SZrAotLlvmInstructionContext *instruction;
    TZrUInt32 base; /* temp holding the function slot of the frame */
    TZrChar slowLabel[96];
} SZrFastPath;

SZrAotLlvmFastPathPlan backend_aot_llvm_fast_path_plan(TZrUInt32 opcode) {
#define PLAN(KIND, OPERATION, CONSTANT)                                                                                \
    do {                                                                                                               \
        SZrAotLlvmFastPathPlan plan = {KIND, OPERATION, CONSTANT};                                                     \
        return plan;                                                                                                   \
    } while (0)
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(GET_STACK):
        case ZR_INSTRUCTION_ENUM(SET_STACK): PLAN(FAST_COPY, ZR_NULL, ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(GET_CONSTANT): PLAN(FAST_CONSTANT, ZR_NULL, ZR_TRUE);
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL): PLAN(FAST_RESET_NULL, ZR_NULL, ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(ADD_INT):
        case ZR_INSTRUCTION_ENUM(ADD_INT_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_PLAIN_DEST): PLAN(FAST_ADD, "add", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(ADD_INT_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_INT_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST_PLAIN_DEST): PLAN(FAST_ADD, "add", ZR_TRUE);
        case ZR_INSTRUCTION_ENUM(SUB_INT):
        case ZR_INSTRUCTION_ENUM(SUB_INT_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_PLAIN_DEST): PLAN(FAST_SUB, "sub", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(SUB_INT_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_INT_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST_PLAIN_DEST): PLAN(FAST_SUB, "sub", ZR_TRUE);
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_PLAIN_DEST): PLAN(FAST_MUL, "mul", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST_PLAIN_DEST): PLAN(FAST_MUL, "mul", ZR_TRUE);
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST_PLAIN_DEST): PLAN(FAST_DIV, "sdiv", ZR_TRUE);
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST_PLAIN_DEST): PLAN(FAST_MOD, "srem", ZR_TRUE);
        case ZR_INSTRUCTION_ENUM(BITWISE_AND): PLAN(FAST_BITS, "and", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(BITWISE_OR): PLAN(FAST_BITS, "or", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(BITWISE_XOR): PLAN(FAST_BITS, "xor", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_SIGNED): PLAN(FAST_COMPARE_INT, "eq", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_SIGNED): PLAN(FAST_COMPARE_INT, "ne", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_SIGNED): PLAN(FAST_COMPARE_INT, "slt", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_SIGNED): PLAN(FAST_COMPARE_INT, "sle", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_SIGNED): PLAN(FAST_COMPARE_INT, "sgt", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_SIGNED): PLAN(FAST_COMPARE_INT, "sge", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_FLOAT): PLAN(FAST_COMPARE_FLOAT, "olt", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_FLOAT): PLAN(FAST_COMPARE_FLOAT, "ole", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_FLOAT): PLAN(FAST_COMPARE_FLOAT, "ogt", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_FLOAT): PLAN(FAST_COMPARE_FLOAT, "oge", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(ADD_FLOAT): PLAN(FAST_FLOAT, "fadd", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(SUB_FLOAT): PLAN(FAST_FLOAT, "fsub", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(MUL_FLOAT): PLAN(FAST_FLOAT, "fmul", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(DIV_FLOAT): PLAN(FAST_FLOAT, "fdiv", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(ADD_FLOAT_CONST): PLAN(FAST_FLOAT, "fadd", ZR_TRUE);
        case ZR_INSTRUCTION_ENUM(MUL_FLOAT_CONST): PLAN(FAST_FLOAT, "fmul", ZR_TRUE);
        case ZR_INSTRUCTION_ENUM(JUMP): PLAN(FAST_JUMP, ZR_NULL, ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE): PLAN(FAST_JUMP_IF_FALSE, ZR_NULL, ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED): PLAN(FAST_JUMP_COMPARE, "sgt", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED): PLAN(FAST_JUMP_COMPARE, "sle", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED): PLAN(FAST_JUMP_COMPARE, "ne", ZR_FALSE);
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST): PLAN(FAST_JUMP_COMPARE, "sge", ZR_TRUE);
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST): PLAN(FAST_JUMP_COMPARE, "sgt", ZR_TRUE);
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST): PLAN(FAST_JUMP_COMPARE, "ne", ZR_TRUE);
        default: PLAN(FAST_NONE, ZR_NULL, ZR_FALSE);
    }
#undef PLAN
}

static TZrUInt32 next_temp(const SZrFastPath *path) {
    return backend_aot_llvm_next_temp(path->context->tempCounter);
}

static TZrUInt32 slot_pointer(const SZrFastPath *path, TZrUInt32 slot) {
    const SZrAotLlvmTargetLayout *layout = backend_aot_llvm_target_layout();
    return backend_aot_llvm_emit_byte_offset_pointer(path->context->file, path->context->tempCounter, path->base,
                                                     ((TZrSize)slot + 1u) * layout->slotSize + layout->slotValueOffset);
}

static TZrUInt32 load_field(const SZrFastPath *path, TZrUInt32 value, TZrUInt32 field, const TZrChar *type) {
    TZrUInt32 address = backend_aot_llvm_emit_value_field_pointer(path->context->file, path->context->tempCounter,
                                                                  value, field);
    TZrUInt32 loaded = next_temp(path);
    fprintf(path->context->file, "  %%t%u = load %s, ptr %%t%u, align %u\n", loaded, type, address,
            backend_aot_llvm_value_field_alignment(field));
    return loaded;
}

static TZrUInt32 compare_word(const SZrFastPath *path, const TZrChar *predicate, const TZrChar *type, TZrUInt32 left,
                              TZrUInt32 right) {
    TZrUInt32 result = next_temp(path);
    fprintf(path->context->file, "  %%t%u = icmp %s %s %%t%u, %u\n", result, predicate, type, left, right);
    return result;
}

/* Continues only when the condition holds; otherwise the full step takes over. */
static void require(const SZrFastPath *path, TZrUInt32 condition) {
    TZrUInt32 label = next_temp(path);
    fprintf(path->context->file, "  br i1 %%t%u, label %%zr_aot_fast_%u, label %%%s\nzr_aot_fast_%u:\n", condition,
            label, path->slowLabel, label);
}

static void require_type(const SZrFastPath *path, TZrUInt32 value, EZrValueType type) {
    require(path, compare_word(path, "eq", "i32", load_field(path, value, FIELD_TYPE, "i32"), (TZrUInt32)type));
}

static void require_unowned(const SZrFastPath *path, TZrUInt32 value) {
    require(path, compare_word(path, "eq", "i32", load_field(path, value, FIELD_OWNERSHIP, "i32"),
                               (TZrUInt32)ZR_OWNERSHIP_VALUE_KIND_NONE));
}

static void store_field(const SZrFastPath *path, TZrUInt32 value, TZrUInt32 field, const TZrChar *typeAndValue) {
    TZrUInt32 address = backend_aot_llvm_emit_value_field_pointer(path->context->file, path->context->tempCounter,
                                                                  value, field);
    fprintf(path->context->file, "  store %s, ptr %%t%u, align %u\n", typeAndValue, address,
            backend_aot_llvm_value_field_alignment(field));
}

static void go_to(const SZrFastPath *path, const TZrChar *label) {
    fprintf(path->context->file, "  br label %%%s\n", label);
}

static void store_result(const SZrFastPath *path, TZrUInt32 temp, EZrValueType type) {
    TZrChar bits[32];
    snprintf(bits, sizeof(bits), "%%t%u", temp);
    backend_aot_llvm_emit_fast_set_bits(path->context->file, path->context->tempCounter,
                                        slot_pointer(path, path->instruction->destinationSlot), bits, type);
    go_to(path, path->instruction->nextLabel);
}

static const SZrTypeValue *constant_at(const SZrFastPath *path, TZrInt64 index) {
    const SZrFunction *function = path->context->entry->function;
    return index >= 0 && function->constantValueList != ZR_NULL && (TZrUInt64)index < function->constantValueLength
                   ? &function->constantValueList[index]
                   : ZR_NULL;
}

/* A slot that stores a struct inline has its own copy rules. */
static TZrBool slot_is_plain(const SZrFastPath *path, TZrUInt32 slot) {
    const SZrFunctionFrameSlotLayout *layout =
            ZrCore_Function_FindFrameSlotLayout(path->context->entry->function, slot);
    return (TZrBool)(layout == ZR_NULL ||
                     layout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT);
}

static TZrBool constant_bits(const SZrTypeValue *constant, TZrUInt64 *bits) {
    if (constant == ZR_NULL) return ZR_FALSE;
    *bits = 0u;
    if (constant->type == ZR_VALUE_TYPE_NULL) return ZR_TRUE;
    if (constant->type == ZR_VALUE_TYPE_BOOL) {
        *bits = constant->value.nativeObject.nativeBool ? 1u : 0u;
        return ZR_TRUE;
    }
    if (!ZR_VALUE_IS_TYPE_NUMBER(constant->type)) return ZR_FALSE;
    *bits = constant->value.nativeObject.nativeUInt64;
    return ZR_TRUE;
}

static TZrBool jump_target(const SZrFastPath *path, TZrInt64 offset, TZrChar *label, TZrSize labelSize) {
    TZrInt64 target = (TZrInt64)path->instruction->instructionIndex + offset + 1;
    if (target < 0 || target >= (TZrInt64)path->context->instructionCount) return ZR_FALSE;
    backend_aot_llvm_make_instruction_label(label, labelSize, path->context->entry->flatIndex, (TZrUInt32)target,
                                            ZR_NULL);
    return ZR_TRUE;
}

static void open_path(SZrFastPath *path, TZrUInt32 hooks) {
    FILE *file = path->context->file;
    TZrUInt32 pointerSize = backend_aot_llvm_target_layout()->pointerSize;
    TZrUInt32 address = next_temp(path);
    TZrUInt32 signal = next_temp(path);
    TZrUInt32 word = next_temp(path);
    TZrUInt32 line = next_temp(path);

    fprintf(file, "  ; zr_aot_llvm_fast_path op=%u\n", path->instruction->opcode);
    fprintf(file, "  %%t%u = getelementptr %%ZrAotGeneratedFrame, ptr %%frame, i32 0, i32 %u\n", address,
            ZR_AOT_LLVM_FRAME_STEP_SIGNAL_FIELD);
    fprintf(file, "  %%t%u = load ptr, ptr %%t%u, align %u\n", signal, address, pointerSize);
    fprintf(file, "  %%t%u = load volatile i32, ptr %%t%u, align 4\n", word, signal);
    fprintf(file, "  %%t%u = and i32 %%t%u, %u\n", line, word, hooks);
    require(path, compare_word(path, "eq", "i32", line, 0u));
}

static void open_frame(SZrFastPath *path) {
    FILE *file = path->context->file;
    TZrUInt32 pointerSize = backend_aot_llvm_target_layout()->pointerSize;
    TZrUInt32 address = next_temp(path);
    TZrUInt32 callInfo = next_temp(path);

    path->base = next_temp(path);
    fprintf(file, "  %%t%u = getelementptr %%ZrAotGeneratedFrame, ptr %%frame, i32 0, i32 %u\n", address,
            FRAME_CALL_INFO_FIELD);
    fprintf(file, "  %%t%u = load ptr, ptr %%t%u, align %u\n", callInfo, address, pointerSize);
    fprintf(file, "  %%t%u = load ptr, ptr %%t%u, align %u\n", path->base, callInfo, pointerSize);
}

/* Ownership stays with the full lowering, as do heap objects: copying those may need a clone. */
static void write_copy(SZrFastPath *path) {
    FILE *file = path->context->file;
    TZrUInt32 source = slot_pointer(path, (TZrUInt32)path->instruction->operandA2);
    TZrUInt32 destination = slot_pointer(path, path->instruction->destinationSlot);
    TZrUInt32 type, bits, isGc, isNative, plain, notObject, copyable;
    TZrChar text[32];

    require_unowned(path, source);
    require_unowned(path, destination);
    type = load_field(path, source, FIELD_TYPE, "i32");
    isGc = load_field(path, source, FIELD_IS_GC, "i8");
    plain = compare_word(path, "eq", "i8", isGc, 0u);
    notObject = compare_word(path, "ne", "i32", type, (TZrUInt32)ZR_VALUE_TYPE_OBJECT);
    copyable = next_temp(path);
    fprintf(file, "  %%t%u = or i1 %%t%u, %%t%u\n", copyable, plain, notObject);
    require(path, copyable);
    bits = load_field(path, source, FIELD_VALUE, "i64");
    isNative = load_field(path, source, FIELD_IS_NATIVE, "i8");
    snprintf(text, sizeof(text), "i32 %%t%u", type);
    store_field(path, destination, FIELD_TYPE, text);
    snprintf(text, sizeof(text), "i64 %%t%u", bits);
    store_field(path, destination, FIELD_VALUE, text);
    snprintf(text, sizeof(text), "i8 %%t%u", isGc);
    store_field(path, destination, FIELD_IS_GC, text);
    snprintf(text, sizeof(text), "i8 %%t%u", isNative);
    store_field(path, destination, FIELD_IS_NATIVE, text);
    store_field(path, destination, FIELD_OWNERSHIP, "i32 0");
    store_field(path, destination, FIELD_OWNERSHIP_CONTROL, "ptr null");
    store_field(path, destination, FIELD_OWNERSHIP_WEAK, "ptr null");
    go_to(path, path->instruction->nextLabel);
}

static void write_immediate(SZrFastPath *path, TZrUInt64 value, EZrValueType type) {
    TZrUInt32 destination = slot_pointer(path, path->instruction->destinationSlot);
    TZrChar bits[32];

    require_unowned(path, destination);
    snprintf(bits, sizeof(bits), "%" PRId64, (int64_t)value);
    backend_aot_llvm_emit_fast_set_bits(path->context->file, path->context->tempCounter, destination, bits, type);
    go_to(path, path->instruction->nextLabel);
}

/* Loads one operand as text after checking its type; constants become immediates. */
static void read_operand(SZrFastPath *path, TZrUInt32 slot, const SZrTypeValue *constant, EZrValueType type,
                         TZrChar *text, TZrSize textSize) {
    if (constant != ZR_NULL) {
        if (type == ZR_VALUE_TYPE_DOUBLE) {
            snprintf(text, textSize, "0x%016" PRIX64, (uint64_t)constant->value.nativeObject.nativeUInt64);
        } else {
            snprintf(text, textSize, "%" PRId64, (int64_t)constant->value.nativeObject.nativeInt64);
        }
    } else {
        TZrUInt32 value = slot_pointer(path, slot);
        require_type(path, value, type);
        snprintf(text, textSize, "%%t%u",
                 load_field(path, value, FIELD_VALUE, type == ZR_VALUE_TYPE_DOUBLE ? "double" : "i64"));
    }
}

/* A sum overflows when both operands differ in sign from it; a difference when
 * the operands differ in sign and the result's sign is not the left one's. */
static void require_no_overflow(SZrFastPath *path, TZrBool subtract, const TZrChar *left, const TZrChar *right,
                                TZrUInt32 result) {
    FILE *file = path->context->file;
    TZrUInt32 first = next_temp(path);
    TZrUInt32 second = next_temp(path);
    TZrUInt32 both = next_temp(path);
    TZrUInt32 safe = next_temp(path);

    fprintf(file, "  %%t%u = xor i64 %%t%u, %s\n", first, result, left);
    if (subtract) fprintf(file, "  %%t%u = xor i64 %s, %s\n", second, left, right);
    else fprintf(file, "  %%t%u = xor i64 %%t%u, %s\n", second, result, right);
    fprintf(file, "  %%t%u = and i64 %%t%u, %%t%u\n", both, first, second);
    fprintf(file, "  %%t%u = icmp sge i64 %%t%u, 0\n", safe, both);
    require(path, safe);
}

/* The product of two 32-bit values always fits in 64 bits. */
static void require_32_bits(SZrFastPath *path, const TZrChar *operand) {
    FILE *file = path->context->file;
    TZrUInt32 narrow = next_temp(path);
    TZrUInt32 wide = next_temp(path);
    TZrUInt32 same = next_temp(path);

    fprintf(file, "  %%t%u = trunc i64 %s to i32\n", narrow, operand);
    fprintf(file, "  %%t%u = sext i32 %%t%u to i64\n", wide, narrow);
    fprintf(file, "  %%t%u = icmp eq i64 %%t%u, %s\n", same, wide, operand);
    require(path, same);
}

static void write_integer(SZrFastPath *path, const SZrAotLlvmFastPathPlan *plan, const SZrTypeValue *constant) {
    FILE *file = path->context->file;
    TZrChar left[32];
    TZrChar right[32];
    TZrUInt32 result;

    read_operand(path, path->instruction->operandA1, ZR_NULL, ZR_VALUE_TYPE_INT64, left, sizeof(left));
    read_operand(path, path->instruction->operandB1, constant, ZR_VALUE_TYPE_INT64, right, sizeof(right));
    if (plan->kind == FAST_MUL) {
        require_32_bits(path, left);
        if (constant == ZR_NULL) require_32_bits(path, right);
    }
    result = next_temp(path);
    fprintf(file, "  %%t%u = %s i64 %s, %s\n", result, plan->operation, left, right);
    if (plan->kind == FAST_ADD || plan->kind == FAST_SUB) {
        require_no_overflow(path, (TZrBool)(plan->kind == FAST_SUB), left, right, result);
    }
    store_result(path, result, ZR_VALUE_TYPE_INT64);
}

static void write_compare(SZrFastPath *path, const SZrAotLlvmFastPathPlan *plan) {
    TZrBool isFloat = (TZrBool)(plan->kind == FAST_COMPARE_FLOAT);
    EZrValueType type = isFloat ? ZR_VALUE_TYPE_DOUBLE : ZR_VALUE_TYPE_INT64;
    TZrChar left[32];
    TZrChar right[32];
    TZrUInt32 result;
    TZrUInt32 bits;

    read_operand(path, path->instruction->operandA1, ZR_NULL, type, left, sizeof(left));
    read_operand(path, path->instruction->operandB1, ZR_NULL, type, right, sizeof(right));
    result = next_temp(path);
    bits = next_temp(path);
    fprintf(path->context->file, "  %%t%u = %s %s %s %s, %s\n", result, isFloat ? "fcmp" : "icmp", plan->operation,
            isFloat ? "double" : "i64", left, right);
    fprintf(path->context->file, "  %%t%u = zext i1 %%t%u to i64\n", bits, result);
    store_result(path, bits, ZR_VALUE_TYPE_BOOL);
}

static void write_float(SZrFastPath *path, const SZrAotLlvmFastPathPlan *plan, const SZrTypeValue *constant) {
    TZrChar left[32];
    TZrChar right[32];
    TZrUInt32 result;
    TZrUInt32 bits;

    read_operand(path, path->instruction->operandA1, ZR_NULL, ZR_VALUE_TYPE_DOUBLE, left, sizeof(left));
    read_operand(path, path->instruction->operandB1, constant, ZR_VALUE_TYPE_DOUBLE, right, sizeof(right));
    result = next_temp(path);
    bits = next_temp(path);
    fprintf(path->context->file, "  %%t%u = %s double %s, %s\n", result, plan->operation, left, right);
    fprintf(path->context->file, "  %%t%u = bitcast double %%t%u to i64\n", bits, result);
    store_result(path, bits, ZR_VALUE_TYPE_DOUBLE);
}

static void write_jump_if_false(SZrFastPath *path, const TZrChar *targetLabel) {
    TZrUInt32 value = slot_pointer(path, path->instruction->destinationSlot);
    TZrUInt32 isFalse;

    require_type(path, value, ZR_VALUE_TYPE_BOOL);
    isFalse = compare_word(path, "eq", "i8", load_field(path, value, FIELD_VALUE, "i8"), 0u);
    fprintf(path->context->file, "  br i1 %%t%u, label %%%s, label %%%s\n", isFalse, targetLabel,
            path->instruction->nextLabel);
}

static void write_jump_compare(SZrFastPath *path, const SZrAotLlvmFastPathPlan *plan, const SZrTypeValue *constant,
                               const TZrChar *targetLabel) {
    TZrChar left[32];
    TZrChar right[32];
    TZrUInt32 taken;

    read_operand(path, path->instruction->destinationSlot, ZR_NULL, ZR_VALUE_TYPE_INT64, left, sizeof(left));
    read_operand(path, path->instruction->operandA1, constant, ZR_VALUE_TYPE_INT64, right, sizeof(right));
    taken = next_temp(path);
    fprintf(path->context->file, "  %%t%u = icmp %s i64 %s, %s\n", taken, plan->operation, left, right);
    fprintf(path->context->file, "  br i1 %%t%u, label %%%s, label %%%s\n", taken, targetLabel,
            path->instruction->nextLabel);
}

static TZrUInt32 load_frame_pointer(const SZrFastPath *path, TZrUInt32 field) {
    TZrUInt32 address = next_temp(path);
    TZrUInt32 pointer = next_temp(path);
    fprintf(path->context->file, "  %%t%u = getelementptr %%ZrAotGeneratedFrame, ptr %%frame, i32 0, i32 %u\n", address,
            field);
    fprintf(path->context->file, "  %%t%u = load ptr, ptr %%t%u, align %u\n", pointer, address,
            backend_aot_llvm_target_layout()->pointerSize);
    return pointer;
}

/* Skips a function that gave up recently: its next calls would likely do so too. */
static void require_not_paused(SZrFastPath *path, TZrUInt32 flatIndex) {
    FILE *file = path->context->file;
    TZrUInt32 pause = backend_aot_llvm_emit_byte_offset_pointer(file, path->context->tempCounter,
                                                                load_frame_pointer(path, FRAME_FUNCTION_STATES_FIELD),
                                                                (TZrSize)flatIndex * sizeof(ZrAotFunctionState) +
                                                                        offsetof(ZrAotFunctionState, scalarCallsToSkip));
    TZrUInt32 skip = next_temp(path);
    TZrUInt32 less = next_temp(path);
    TZrUInt32 ready;

    fprintf(file, "  %%t%u = load i32, ptr %%t%u, align 4\n", skip, pause);
    ready = compare_word(path, "eq", "i32", skip, 0u);
    fprintf(file, "  br i1 %%t%u, label %%zr_aot_scalar_ready_%u, label %%zr_aot_scalar_paused_%u\n", ready, ready, ready);
    fprintf(file,
            "zr_aot_scalar_paused_%u:\n  %%t%u = sub i32 %%t%u, 1\n  store i32 %%t%u, ptr %%t%u, align 4\n"
            "  br label %%%s\nzr_aot_scalar_ready_%u:\n",
            ready, less, skip, less, pause, path->slowLabel, ready);
}

/* Calls the scalar version of a function. The arguments' types are checked here; the callee relies on them. */
static TZrBool write_scalar_call(const SZrAotLlvmLoweringContext *context,
                                 const SZrAotLlvmInstructionContext *instruction) {
    FILE *file = context->file;
    const SZrAotLlvmScalarFunction *callee;
    SZrAotLlvmScalarCallSite site;
    TZrUInt32 arguments[ZR_AOT_LLVM_SCALAR_MAX_PARAMETERS];
    TZrUInt32 flatIndex = 0u;
    TZrUInt32 destination;
    TZrUInt32 result;
    TZrUInt32 failed;
    TZrUInt32 fine;
    TZrChar text[96];
    SZrFastPath path;

    callee = backend_aot_llvm_scalar_call_target(context->scalarFunctions, context->state, context->functionTable,
                                                 context->entry->function, instruction->instructionIndex, &flatIndex);
    if (callee == ZR_NULL ||
        ZrCore_Function_FindOptionalReceiverCallSite(context->entry->function, instruction->instructionIndex) != ZR_NULL) {
        return ZR_FALSE;
    }
    path.context = context;
    path.instruction = instruction;
    (void)backend_aot_llvm_scalar_call_site(&context->entry->function->instructionsList[instruction->instructionIndex],
                                            &site);
    if (!slot_is_plain(&path, site.destination)) return ZR_FALSE;
    for (TZrUInt32 index = 0u; index < site.argumentCount; index++) {
        if (!slot_is_plain(&path, site.callee + 1u + index)) return ZR_FALSE;
    }

    backend_aot_llvm_make_instruction_label(path.slowLabel, sizeof(path.slowLabel), context->entry->flatIndex,
                                            instruction->instructionIndex, "step");
    open_path(&path, ZR_AOT_LLVM_SCALAR_HOOKS);
    require_not_paused(&path, flatIndex);
    open_frame(&path);
    require_unowned(&path, slot_pointer(&path, site.destination));
    for (TZrUInt32 index = 0u; index < site.argumentCount; index++) {
        TZrUInt32 value = slot_pointer(&path, site.callee + 1u + index);
        TZrUInt8 type = callee->parameters[index];

        require_type(&path, value, backend_aot_llvm_scalar_value_type(type));
        if (type == ZR_AOT_LLVM_SCALAR_BOOL) {
            TZrUInt32 set = compare_word(&path, "ne", "i8", load_field(&path, value, FIELD_VALUE, "i8"), 0u);
            arguments[index] = next_temp(&path);
            fprintf(file, "  %%t%u = zext i1 %%t%u to i64\n", arguments[index], set);
        } else {
            arguments[index] = load_field(&path, value, FIELD_VALUE, "i64");
        }
    }
    result = next_temp(&path);
    failed = next_temp(&path);
    fprintf(file, "  store i32 0, ptr %%scalar_run, align 4\n  %%t%u = call i64 @zr_aot_scalar_fn_%u(ptr %%scalar_run, i64 %u",
            result, flatIndex, ZR_AOT_LLVM_SCALAR_STACK_BYTES);
    for (TZrUInt32 index = 0u; index < site.argumentCount; index++) fprintf(file, ", i64 %%t%u", arguments[index]);
    fprintf(file, ")\n  %%t%u = load i32, ptr %%scalar_run, align 4\n", failed);
    fine = compare_word(&path, "eq", "i32", failed, 0u);
    fprintf(file,
            "  br i1 %%t%u, label %%zr_aot_scalar_done_%u, label %%zr_aot_scalar_gave_up_%u\n"
            "zr_aot_scalar_gave_up_%u:\n  call void @ZrLibrary_AotRuntime_PauseScalarCalls(ptr %%frame, i32 %u)\n"
            "  br label %%%s\nzr_aot_scalar_done_%u:\n",
            fine, fine, fine, fine, flatIndex, path.slowLabel, fine);
    /* A poll in the callee may have moved the stack. */
    open_frame(&path);
    destination = slot_pointer(&path, site.destination);
    snprintf(text, sizeof(text), "%%t%u", result);
    backend_aot_llvm_emit_fast_set_bits(file, context->tempCounter, destination, text,
                                        backend_aot_llvm_scalar_value_type(callee->result));
    if (site.isTail) {
        backend_aot_llvm_make_instruction_label(text, sizeof(text), context->entry->flatIndex,
                                                instruction->instructionIndex, "tail_return");
        go_to(&path, text);
    } else {
        go_to(&path, instruction->nextLabel);
    }
    fprintf(file, "%s:\n", path.slowLabel);
    return ZR_TRUE;
}

void backend_aot_llvm_write_scalar_run(const SZrAotLlvmLoweringContext *context) {
    const SZrFunction *function = context->entry->function;
    TZrUInt32 pointerSize = backend_aot_llvm_target_layout()->pointerSize;
    TZrUInt32 polls;
    TZrUInt32 state;
    TZrUInt32 frame;
    TZrUInt32 flatIndex;
    TZrUInt32 index = 0u;

    while (index < context->instructionCount &&
           backend_aot_llvm_scalar_call_target(context->scalarFunctions, context->state, context->functionTable,
                                               function, index, &flatIndex) == ZR_NULL) {
        index++;
    }
    if (index == context->instructionCount) return;
    polls = backend_aot_llvm_next_temp(context->tempCounter);
    state = backend_aot_llvm_next_temp(context->tempCounter);
    frame = backend_aot_llvm_next_temp(context->tempCounter);
    fprintf(context->file,
            "  %%scalar_run = alloca %%ZrAotScalarRun, align 8\n"
            "  %%t%u = getelementptr %%ZrAotScalarRun, ptr %%scalar_run, i32 0, i32 1\n"
            "  store i32 %u, ptr %%t%u, align 4\n"
            "  %%t%u = getelementptr %%ZrAotScalarRun, ptr %%scalar_run, i32 0, i32 2\n"
            "  store ptr %%state, ptr %%t%u, align %u\n"
            "  %%t%u = getelementptr %%ZrAotScalarRun, ptr %%scalar_run, i32 0, i32 3\n"
            "  store ptr %%frame, ptr %%t%u, align %u\n",
            polls, ZR_AOT_LLVM_SCALAR_POLL_INTERVAL, polls, state, state, pointerSize, frame, frame, pointerSize);
}

void backend_aot_llvm_write_fast_path(const SZrAotLlvmLoweringContext *context,
                                      const SZrAotLlvmInstructionContext *instruction) {
    SZrAotLlvmFastPathPlan plan;
    SZrFastPath path;
    const SZrTypeValue *constant = ZR_NULL;
    TZrUInt64 bits = 0u;
    TZrChar targetLabel[96];

    if (context == ZR_NULL || instruction == ZR_NULL || context->entry == ZR_NULL ||
        context->entry->function == ZR_NULL) {
        return;
    }
    if (write_scalar_call(context, instruction)) return;
    plan = backend_aot_llvm_fast_path_plan(instruction->opcode);
    memset(&path, 0, sizeof(path));
    path.context = context;
    path.instruction = instruction;

    /* Every case that cannot be decided at run time is refused before any text is written. */
    switch (plan.kind) {
        case FAST_NONE:
            return;
        case FAST_COPY:
            if (instruction->operandA2 < 0 || (TZrUInt32)instruction->operandA2 == instruction->destinationSlot ||
                !slot_is_plain(&path, instruction->destinationSlot) ||
                !slot_is_plain(&path, (TZrUInt32)instruction->operandA2)) {
                return;
            }
            break;
        case FAST_CONSTANT:
            constant = constant_at(&path, instruction->operandA2);
            if (!constant_bits(constant, &bits)) return;
            break;
        case FAST_ADD:
        case FAST_SUB:
        case FAST_MUL:
        case FAST_DIV:
        case FAST_MOD:
            if (!plan.rightIsConstant) break;
            constant = constant_at(&path, instruction->operandB1);
            if (constant == ZR_NULL || constant->type != ZR_VALUE_TYPE_INT64) return;
            /* Positive divisors neither fault nor overflow. */
            if ((plan.kind == FAST_DIV || plan.kind == FAST_MOD) && constant->value.nativeObject.nativeInt64 <= 0) {
                return;
            }
            if (plan.kind == FAST_MUL && (constant->value.nativeObject.nativeInt64 > INT32_MAX ||
                                          constant->value.nativeObject.nativeInt64 < INT32_MIN)) {
                return;
            }
            break;
        case FAST_FLOAT:
            if (!plan.rightIsConstant) break;
            constant = constant_at(&path, instruction->operandB1);
            if (constant == ZR_NULL || constant->type != ZR_VALUE_TYPE_DOUBLE) return;
            break;
        case FAST_JUMP:
        case FAST_JUMP_IF_FALSE:
            if (!jump_target(&path, instruction->operandA2, targetLabel, sizeof(targetLabel))) return;
            break;
        case FAST_JUMP_COMPARE:
            if (!jump_target(&path, (TZrInt16)instruction->operandB1, targetLabel, sizeof(targetLabel))) return;
            if (!plan.rightIsConstant) break;
            constant = constant_at(&path, instruction->operandA1);
            if (constant == ZR_NULL || constant->type != ZR_VALUE_TYPE_INT64) return;
            break;
        default:
            break;
    }

    backend_aot_llvm_make_instruction_label(path.slowLabel, sizeof(path.slowLabel), context->entry->flatIndex,
                                            instruction->instructionIndex, "step");
    open_path(&path, (TZrUInt32)ZR_DEBUG_HOOK_MASK_LINE);
    if (plan.kind == FAST_JUMP) {
        go_to(&path, targetLabel);
    } else {
        open_frame(&path);
        switch (plan.kind) {
            case FAST_COPY: write_copy(&path); break;
            case FAST_CONSTANT: write_immediate(&path, bits, constant->type); break;
            case FAST_RESET_NULL: write_immediate(&path, 0u, ZR_VALUE_TYPE_NULL); break;
            case FAST_COMPARE_INT:
            case FAST_COMPARE_FLOAT: write_compare(&path, &plan); break;
            case FAST_FLOAT: write_float(&path, &plan, constant); break;
            case FAST_JUMP_IF_FALSE: write_jump_if_false(&path, targetLabel); break;
            case FAST_JUMP_COMPARE: write_jump_compare(&path, &plan, constant, targetLabel); break;
            default: write_integer(&path, &plan, constant); break;
        }
    }
    fprintf(context->file, "%s:\n", path.slowLabel);
}
