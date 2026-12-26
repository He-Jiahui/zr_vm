/* 对象、数组及内联数组构造由运行时 helper 完成，创建后清除目标槽调用出处。 */
#include "backend_aot/backend_aot_llvm_emitter.h"

static TZrBool backend_aot_llvm_lower_single_slot_creation_call(const SZrAotLlvmLoweringContext *context,
                                                                const SZrAotLlvmInstructionContext *instruction,
                                                                const TZrChar *helperName) {
    TZrChar argsBuffer[256];

    /* The operand of CREATE_ARRAY is its length, that of CREATE_OBJECT the expected number of entries. */
    if (instruction->opcode == ZR_INSTRUCTION_ENUM(CREATE_ARRAY) || instruction->operandA2 > 1) {
        snprintf(argsBuffer, sizeof(argsBuffer),
                 "ptr %%state, ptr %%frame, i32 %u, i32 %u",
                 (unsigned)instruction->destinationSlot, (unsigned)instruction->operandA2);
    } else {
        snprintf(argsBuffer, sizeof(argsBuffer),
                 "ptr %%state, ptr %%frame, i32 %u",
                 (unsigned)instruction->destinationSlot);
    }
    backend_aot_llvm_write_guarded_call_text(context->file,
                                             context->tempCounter,
                                             helperName,
                                             argsBuffer,
                                             instruction->nextLabel,
                                             context->failLabel);
    return ZR_TRUE;
}

/* `new` makes an object and then converts it to the class. One call does both, and the conversion stays for code
 * that jumps to it. */
static TZrBool backend_aot_llvm_try_lower_instance_creation(const SZrAotLlvmLoweringContext *context,
                                                            const SZrAotLlvmInstructionContext *instruction) {
    const TZrInstruction *convert;
    TZrChar argsBuffer[64];
    TZrChar afterLabel[96];

    if (instruction->instructionIndex + 2u >= context->instructionCount) {
        return ZR_FALSE;
    }
    convert = &context->entry->function->instructionsList[instruction->instructionIndex + 1u];
    if ((convert->instruction.operationCode != ZR_INSTRUCTION_ENUM(TO_OBJECT) &&
         convert->instruction.operationCode != ZR_INSTRUCTION_ENUM(TO_STRUCT)) ||
        convert->instruction.operandExtra != instruction->destinationSlot ||
        convert->instruction.operand.operand1[0] != instruction->destinationSlot) {
        return ZR_FALSE;
    }
    snprintf(argsBuffer, sizeof(argsBuffer), "ptr %%state, ptr %%frame, i32 %u", (unsigned)instruction->instructionIndex);
    backend_aot_llvm_make_instruction_label(
            afterLabel, sizeof(afterLabel), context->entry->flatIndex, instruction->instructionIndex + 2u, ZR_NULL);
    backend_aot_llvm_write_guarded_call_text(context->file,
                                             context->tempCounter,
                                             "ZrLibrary_AotRuntime_CreateInstance",
                                             argsBuffer,
                                             afterLabel,
                                             context->failLabel);
    return ZR_TRUE;
}

static TZrBool backend_aot_llvm_lower_inline_array_creation_call(
        const SZrAotLlvmLoweringContext *context,
        const SZrAotLlvmInstructionContext *instruction) {
    TZrChar argsBuffer[256];

    snprintf(argsBuffer,
             sizeof(argsBuffer),
             "ptr %%state, ptr %%frame, i32 %u, i32 %u, i32 %u",
             (unsigned)instruction->destinationSlot,
             (unsigned)instruction->operandA1,
             (unsigned)instruction->operandB1);
    backend_aot_llvm_write_guarded_call_text(context->file,
                                             context->tempCounter,
                                             "ZrLibrary_AotRuntime_CreateInlineArray",
                                             argsBuffer,
                                             instruction->nextLabel,
                                             context->failLabel);
    return ZR_TRUE;
}

static TZrBool backend_aot_llvm_lower_inline_array_element_place_call(
        const SZrAotLlvmLoweringContext *context,
        const SZrAotLlvmInstructionContext *instruction) {
    TZrChar argsBuffer[256];

    snprintf(argsBuffer,
             sizeof(argsBuffer),
             "ptr %%state, ptr %%frame, i32 %u, i32 %u, i32 %u",
             (unsigned)instruction->destinationSlot,
             (unsigned)instruction->operandA1,
             (unsigned)instruction->operandB1);
    backend_aot_llvm_write_guarded_call_text(context->file,
                                             context->tempCounter,
                                             "ZrLibrary_AotRuntime_BindInlineArrayElementPlace",
                                             argsBuffer,
                                             instruction->nextLabel,
                                             context->failLabel);
    return ZR_TRUE;
}

TZrBool backend_aot_llvm_lower_creation_value_family(const SZrAotLlvmLoweringContext *context,
                                                     const SZrAotLlvmInstructionContext *instruction) {
    if (context == ZR_NULL || instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (instruction->opcode) {
        case ZR_INSTRUCTION_ENUM(CREATE_OBJECT):
            return backend_aot_llvm_try_lower_instance_creation(context, instruction) ||
                   backend_aot_llvm_lower_single_slot_creation_call(context,
                                                                    instruction,
                                                                    instruction->operandA2 > 1
                                                                            ? "ZrLibrary_AotRuntime_CreateObjectWithCapacity"
                                                                            : "ZrLibrary_AotRuntime_CreateObject");
        case ZR_INSTRUCTION_ENUM(CREATE_ARRAY):
            return backend_aot_llvm_lower_single_slot_creation_call(context,
                                                                    instruction,
                                                                    "ZrLibrary_AotRuntime_CreateArrayWithLength");
        case ZR_INSTRUCTION_ENUM(CREATE_INLINE_ARRAY):
            return backend_aot_llvm_lower_inline_array_creation_call(context, instruction);
        case ZR_INSTRUCTION_ENUM(BIND_INLINE_ARRAY_ELEMENT_PLACE):
            return backend_aot_llvm_lower_inline_array_element_place_call(context, instruction);
        default:
            return ZR_FALSE;
    }
}
