/* 索引读写及合并数组操作按操作码调用运行时。 */
#include "backend_aot/backend_aot_llvm_emitter.h"

static TZrBool backend_aot_llvm_lower_triple_slot_index_call(const SZrAotLlvmLoweringContext *context,
                                                             const SZrAotLlvmInstructionContext *instruction,
                                                             const TZrChar *helperName) {
    TZrChar argsBuffer[256];

    snprintf(argsBuffer,
             sizeof(argsBuffer),
             "ptr %%state, ptr %%frame, i32 %u, i32 %u, i32 %u",
             (unsigned)instruction->destinationSlot,
             (unsigned)instruction->operandA1,
             (unsigned)instruction->operandB1);
    backend_aot_llvm_write_guarded_call_text(context->file,
                                             context->tempCounter,
                                             helperName,
                                             argsBuffer,
                                             instruction->nextLabel,
                                             context->failLabel);
    return ZR_TRUE;
}

static TZrBool backend_aot_llvm_lower_super_array_add_int4(const SZrAotLlvmLoweringContext *context,
                                                           const SZrAotLlvmInstructionContext *instruction) {
    TZrChar argsBuffer[256];

    snprintf(argsBuffer,
             sizeof(argsBuffer),
             "ptr %%state, ptr %%frame, i32 %u, i32 %u",
             (unsigned)instruction->operandA1,
             (unsigned)instruction->operandB1);
    backend_aot_llvm_write_guarded_call_text(context->file,
                                             context->tempCounter,
                                             "ZrLibrary_AotRuntime_SuperArrayAddInt4",
                                             argsBuffer,
                                             instruction->nextLabel,
                                             context->failLabel);
    return ZR_TRUE;
}

static TZrBool backend_aot_llvm_lower_super_array_add_int4_const(const SZrAotLlvmLoweringContext *context,
                                                                 const SZrAotLlvmInstructionContext *instruction) {
    TZrChar argsBuffer[256];

    snprintf(argsBuffer,
             sizeof(argsBuffer),
             "ptr %%state, ptr %%frame, i32 %u, i32 %u",
             (unsigned)instruction->operandA1,
             (unsigned)instruction->operandB1);
    backend_aot_llvm_write_guarded_call_text(context->file,
                                             context->tempCounter,
                                             "ZrLibrary_AotRuntime_SuperArrayAddInt4Const",
                                             argsBuffer,
                                             instruction->nextLabel,
                                             context->failLabel);
    return ZR_TRUE;
}

static TZrBool backend_aot_llvm_lower_super_array_fill_int4_const(const SZrAotLlvmLoweringContext *context,
                                                                  const SZrAotLlvmInstructionContext *instruction) {
    TZrChar argsBuffer[256];

    snprintf(argsBuffer,
             sizeof(argsBuffer),
             "ptr %%state, ptr %%frame, i32 %u, i32 %u, i32 %u",
             (unsigned)instruction->operandA1,
             (unsigned)instruction->operandB1,
             (unsigned)instruction->destinationSlot);
    backend_aot_llvm_write_guarded_call_text(context->file,
                                             context->tempCounter,
                                             "ZrLibrary_AotRuntime_SuperArrayFillInt4Const",
                                             argsBuffer,
                                             instruction->nextLabel,
                                             context->failLabel);
    return ZR_TRUE;
}

TZrBool backend_aot_llvm_lower_index_value_family(const SZrAotLlvmLoweringContext *context,
                                                  const SZrAotLlvmInstructionContext *instruction) {
    if (context == ZR_NULL || instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (instruction->opcode) {
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_BIND_ITEMS):
            {
                TZrChar argsBuffer[192];
                snprintf(argsBuffer,
                         sizeof(argsBuffer),
                         "ptr %%state, ptr %%frame, i32 %u, i32 %u",
                         (unsigned)instruction->destinationSlot,
                         (unsigned)instruction->operandA2);
                backend_aot_llvm_write_guarded_call_text(context->file,
                                                         context->tempCounter,
                                                         "ZrLibrary_AotRuntime_SuperArrayBindItems",
                                                         argsBuffer,
                                                         instruction->nextLabel,
                                                         context->failLabel);
            }
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(GET_BY_INDEX):
            return backend_aot_llvm_lower_triple_slot_index_call(context,
                                                                 instruction,
                                                                 "ZrLibrary_AotRuntime_GetByIndex");
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_ITEMS):
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST):
            return backend_aot_llvm_lower_triple_slot_index_call(
                    context, instruction, "ZrLibrary_AotRuntime_SuperArrayGetIntBoundItems");
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT):
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_PLAIN_DEST):
            return backend_aot_llvm_lower_triple_slot_index_call(context,
                                                                 instruction,
                                                                 "ZrLibrary_AotRuntime_SuperArrayGetInt");
        case ZR_INSTRUCTION_ENUM(SET_BY_INDEX):
            return backend_aot_llvm_lower_triple_slot_index_call(context,
                                                                 instruction,
                                                                 "ZrLibrary_AotRuntime_SetByIndex");
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT):
            return backend_aot_llvm_lower_triple_slot_index_call(context,
                                                                 instruction,
                                                                 "ZrLibrary_AotRuntime_SuperArraySetInt");
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT_ITEMS):
            return backend_aot_llvm_lower_triple_slot_index_call(
                    context, instruction, "ZrLibrary_AotRuntime_SuperArraySetIntBoundItems");
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_ADD_INT):
            return backend_aot_llvm_lower_triple_slot_index_call(context,
                                                                 instruction,
                                                                 "ZrLibrary_AotRuntime_SuperArrayAddInt");
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_ADD_INT4):
            return backend_aot_llvm_lower_super_array_add_int4(context, instruction);
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_ADD_INT4_CONST):
            return backend_aot_llvm_lower_super_array_add_int4_const(context, instruction);
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_FILL_INT4_CONST):
            return backend_aot_llvm_lower_super_array_fill_int4_const(context, instruction);
        default:
            return ZR_FALSE;
    }
}
