#include "backend_aot/backend_aot_c_function_body.h"

#include "backend_aot/backend_aot_c_emitter.h"
#include "backend_aot/backend_aot_c_frame_descriptor.h"
#include "backend_aot/backend_aot_c_frame_cleanup.h"
#include "backend_aot/backend_aot_c_frame_setup.h"
#include "backend_aot/backend_aot_c_method_metadata.h"
#include "backend_aot/backend_aot_c_reference_locals.h"
#include "backend_aot/backend_aot_c_scalar_locals.h"
#include "backend_aot/backend_aot_c_scalar_stack_copy.h"
#include "backend_aot/backend_aot_c_scalar_semir.h"
#include "backend_aot/backend_aot_c_typed_direct_calls.h"
#include "backend_aot/backend_aot_c_typed_return.h"
#include "backend_aot/backend_aot_c_value_semir.h"
#include "backend_aot/backend_aot_internal.h"
#include "compiler/compiler_native_call_binding.h"
#include "zr_vm_common/zr_runtime_sentinel_conf.h"

/* Typed direct calls may keep their result only in a C scalar local. The
 * implicit return of a tail call must consume that same result representation. */
static void backend_aot_write_c_call_tail_return(FILE *file,
        EZrAotTypedCallResult result, TZrUInt32 slot, TZrBool publishExports) {
    if (result == ZR_AOT_TYPED_CALL_NONE) {
        backend_aot_write_c_tail_return(file, slot, publishExports);
        return;
    }
    if (publishExports) backend_aot_write_c_publish_exports(file);
    switch (result) {
        case ZR_AOT_TYPED_CALL_I64: backend_aot_write_c_direct_return_i64_local(file, slot); break;
        case ZR_AOT_TYPED_CALL_U64: backend_aot_write_c_direct_return_u64_local(file, slot); break;
        case ZR_AOT_TYPED_CALL_F64: backend_aot_write_c_direct_return_f64_local(file, slot); break;
        case ZR_AOT_TYPED_CALL_BOOL: backend_aot_write_c_direct_return_bool_local(file, slot); break;
        default: break;
    }
}

static const SZrAotExecIrInstruction *backend_aot_find_exec_ir_instruction(
        const SZrAotExecIrModule *module,
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 execInstructionIndex) {
    TZrUInt32 instructionIndex;

    if (module == ZR_NULL ||
        functionIr == ZR_NULL ||
        module->instructions == ZR_NULL) {
        return ZR_NULL;
    }

    for (instructionIndex = 0; instructionIndex < functionIr->instructionCount; instructionIndex++) {
        TZrUInt32 moduleInstructionIndex = functionIr->firstInstructionOffset + instructionIndex;
        const SZrAotExecIrInstruction *instruction;

        if (moduleInstructionIndex >= module->instructionCount) {
            break;
        }

        instruction = &module->instructions[moduleInstructionIndex];
        if (instruction->execInstructionIndex == execInstructionIndex) {
            return instruction;
        }
    }

    return ZR_NULL;
}

static TZrUInt32 backend_aot_find_exec_ir_deopt_id(const SZrAotExecIrModule *module,
                                                   const SZrAotExecIrFunction *functionIr,
                                                   TZrUInt32 execInstructionIndex) {
    const SZrAotExecIrInstruction *execIrInstruction =
            backend_aot_find_exec_ir_instruction(module, functionIr, execInstructionIndex);
    return execIrInstruction != ZR_NULL ? execIrInstruction->deoptId : ZR_RUNTIME_SEMIR_DEOPT_ID_NONE;
}

static TZrBool backend_aot_exec_ir_instruction_is_dynamic_call(
        const SZrAotExecIrInstruction *instruction) {
    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    return (TZrBool)(instruction->semIrOpcode == ZR_SEMIR_OPCODE_DYN_CALL ||
                      instruction->semIrOpcode == ZR_SEMIR_OPCODE_DYN_CALL_SPREAD ||
                      instruction->semIrOpcode == ZR_SEMIR_OPCODE_DYN_TAIL_CALL);
}

static TZrBool backend_aot_exec_ir_instruction_has_stable_call_arguments(
        const SZrAotExecIrInstruction *instruction) {
    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    if (instruction->semIrOpcode == ZR_SEMIR_OPCODE_DYN_CALL_SPREAD) {
        return ZR_FALSE;
    }

    return (TZrBool)(backend_aot_exec_ir_instruction_is_dynamic_call(instruction) ||
                     instruction->semIrOpcode == ZR_SEMIR_OPCODE_META_CALL ||
                     instruction->semIrOpcode == ZR_SEMIR_OPCODE_META_TAIL_CALL);
}

static TZrBool backend_aot_target_is_back_edge(TZrUInt32 instructionIndex, TZrUInt32 targetInstructionIndex) {
    return (TZrBool)(targetInstructionIndex <= instructionIndex);
}

static TZrBool backend_aot_instruction_creates_new_owner_in_slot(const TZrInstruction *instruction,
                                                                 TZrUInt32 stackSlot) {
    if (instruction == ZR_NULL || instruction->instruction.operandExtra != stackSlot) {
        return ZR_FALSE;
    }

    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(CREATE_OBJECT):
        case ZR_INSTRUCTION_ENUM(CREATE_ARRAY):
        case ZR_INSTRUCTION_ENUM(CREATE_INLINE_ARRAY):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_instruction_is_heap_store_with_receiver(const TZrInstruction *instruction,
                                                                   TZrUInt32 receiverSlot) {
    if (instruction == ZR_NULL || instruction->instruction.operand.operand1[0] != receiverSlot) {
        return ZR_FALSE;
    }

    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(SET_MEMBER):
        case ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT):
        case ZR_INSTRUCTION_ENUM(SET_BY_INDEX):
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_instruction_is_new_owner_linear_barrier_boundary(const SZrFunction *function,
                                                                            const TZrInstruction *instruction) {
    TZrUInt32 flags;

    if (instruction == ZR_NULL) {
        return ZR_TRUE;
    }

    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(CREATE_OBJECT):
        case ZR_INSTRUCTION_ENUM(CREATE_ARRAY):
        case ZR_INSTRUCTION_ENUM(CREATE_INLINE_ARRAY):
            return ZR_TRUE;
        default:
            break;
    }

    flags = backend_aot_c_step_flags_for_instruction(function, instruction);
    return (TZrBool)((flags & (ZR_AOT_EMITTER_STEP_FLAG_CONTROL_FLOW |
                              ZR_AOT_EMITTER_STEP_FLAG_CALL |
                              ZR_AOT_EMITTER_STEP_FLAG_RETURN)) != 0u);
}

static TZrBool backend_aot_instruction_mentions_slot(const TZrInstruction *instruction, TZrUInt32 stackSlot) {
    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    return (TZrBool)(instruction->instruction.operandExtra == stackSlot ||
                     instruction->instruction.operand.operand1[0] == stackSlot ||
                     instruction->instruction.operand.operand1[1] == stackSlot);
}

static TZrBool backend_aot_c_slot_has_unescaped_new_owner(const SZrFunction *function,
                                                          TZrUInt32 receiverSlot,
                                                          TZrUInt32 instructionIndex) {
    TZrUInt32 scanIndex;

    if (function == ZR_NULL || function->instructionsList == ZR_NULL ||
        receiverSlot >= ZrCore_Function_GetGeneratedFrameSlotCount(function)) {
        return ZR_FALSE;
    }

    scanIndex = instructionIndex;
    while (scanIndex > 0u) {
        const TZrInstruction *previousInstruction;

        scanIndex--;
        previousInstruction = &function->instructionsList[scanIndex];
        if (backend_aot_instruction_creates_new_owner_in_slot(previousInstruction, receiverSlot)) {
            return ZR_TRUE;
        }
        if (backend_aot_instruction_is_heap_store_with_receiver(previousInstruction, receiverSlot)) {
            continue;
        }
        if (backend_aot_instruction_is_new_owner_linear_barrier_boundary(function, previousInstruction)) {
            return ZR_FALSE;
        }
        if (backend_aot_instruction_mentions_slot(previousInstruction, receiverSlot)) {
            return ZR_FALSE;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_instruction_is_call_with_stack_arguments(const TZrInstruction *instruction) {
    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(FUNCTION_CALL):
        case ZR_INSTRUCTION_ENUM(FUNCTION_CALL_SPREAD):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL):
        case ZR_INSTRUCTION_ENUM(FUNCTION_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(DYN_CALL):
        case ZR_INSTRUCTION_ENUM(DYN_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(META_CALL):
        case ZR_INSTRUCTION_ENUM(META_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_META_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_CACHED):
        case ZR_INSTRUCTION_ENUM(SUPER_META_CALL_CACHED):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_TAIL_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_CACHED):
        case ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_CACHED):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_instruction_may_write_stack_slot(const TZrInstruction *instruction,
                                                            TZrUInt32 stackSlot) {
    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    return (TZrBool)(instruction->instruction.operandExtra == stackSlot);
}

static TZrUInt32 backend_aot_call_argument_count(const SZrAotExecIrModule *module,
                                                 const SZrAotExecIrFunction *functionIr,
                                                 TZrUInt32 instructionIndex,
                                                 const TZrInstruction *instruction) {
    const SZrAotExecIrInstruction *execIrInstruction;

    if (instruction == ZR_NULL) {
        return 0u;
    }
    execIrInstruction = backend_aot_find_exec_ir_instruction(module, functionIr, instructionIndex);
    if (backend_aot_exec_ir_instruction_has_stable_call_arguments(execIrInstruction)) {
        return execIrInstruction->operand1;
    }
    if (instruction->instruction.operationCode ==
        ZR_INSTRUCTION_ENUM(FUNCTION_CALL_SPREAD)) {
        return (TZrUInt32)instruction->instruction.operand.operand1[1] + 1u;
    }
    return instruction->instruction.operand.operand1[1];
}

static TZrBool backend_aot_stack_copy_find_upcoming_call(
        const SZrAotExecIrModule *module,
        const SZrAotExecIrFunction *functionIr,
        const SZrFunction *function,
        TZrUInt32 instructionIndex,
        TZrUInt32 destinationSlot,
        TZrUInt32 *outCallBaseSlot,
        TZrUInt32 *outArgumentCount) {
    TZrUInt32 scanIndex;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        instructionIndex + 1u >= function->instructionsLength) {
        return ZR_FALSE;
    }

    for (scanIndex = instructionIndex + 1u; scanIndex < function->instructionsLength; scanIndex++) {
        const TZrInstruction *nextInstruction = &function->instructionsList[scanIndex];

        if (backend_aot_instruction_is_call_with_stack_arguments(nextInstruction)) {
            if (outCallBaseSlot != ZR_NULL) {
                *outCallBaseSlot = nextInstruction->instruction.operand.operand1[0];
            }
            if (outArgumentCount != ZR_NULL) {
                *outArgumentCount = backend_aot_call_argument_count(
                        module, functionIr, scanIndex, nextInstruction);
            }
            return ZR_TRUE;
        }

        if (backend_aot_instruction_may_write_stack_slot(nextInstruction, destinationSlot)) {
            return ZR_FALSE;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_stack_copy_destination_is_next_call_argument(
        const SZrAotExecIrModule *module,
        const SZrAotExecIrFunction *functionIr,
        const SZrFunction *function,
        TZrUInt32 instructionIndex,
        TZrUInt32 destinationSlot) {
    TZrUInt32 callBaseSlot;
    TZrUInt32 argumentCount;

    if (!backend_aot_stack_copy_find_upcoming_call(module,
                                                   functionIr,
                                                   function,
                                                   instructionIndex,
                                                   destinationSlot,
                                                   &callBaseSlot,
                                                   &argumentCount)) {
        return ZR_FALSE;
    }

    return (TZrBool)(argumentCount > 0u &&
                     destinationSlot > callBaseSlot &&
                     destinationSlot - callBaseSlot <= argumentCount);
}

static TZrBool backend_aot_stack_copy_destination_is_next_call_callable(
        const SZrAotExecIrModule *module,
        const SZrAotExecIrFunction *functionIr,
        const SZrFunction *function,
        TZrUInt32 instructionIndex,
        TZrUInt32 destinationSlot) {
    TZrUInt32 callBaseSlot;

    if (!backend_aot_stack_copy_find_upcoming_call(module,
                                                   functionIr,
                                                   function,
                                                   instructionIndex,
                                                   destinationSlot,
                                                   &callBaseSlot,
                                                   ZR_NULL)) {
        return ZR_FALSE;
    }

    return (TZrBool)(destinationSlot == callBaseSlot);
}

static char backend_aot_primitive_scalar_operand_kind_written_before(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 slot,
        TZrUInt32 instructionIndex) {
    TZrUInt32 kindCount = 0u;
    char kind = '\0';

    if (backend_aot_c_scalar_locals_has_bool_slot(functionIr, slot) &&
        backend_aot_c_scalar_locals_bool_value_written_before(functionIr, slot, instructionIndex)) {
        kindCount++;
        kind = 'b';
    }
    if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot) &&
        backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex)) {
        kindCount++;
        kind = 's';
    }
    if (backend_aot_c_scalar_locals_has_u64_slot(functionIr, slot) &&
        backend_aot_c_scalar_locals_u64_written_before(functionIr, slot, instructionIndex)) {
        kindCount++;
        kind = 'u';
    }
    if (backend_aot_c_scalar_locals_has_f64_slot(functionIr, slot) &&
        backend_aot_c_scalar_locals_f64_written_before(functionIr, slot, instructionIndex)) {
        kindCount++;
        kind = 'f';
    }

    return kindCount == 1u ? kind : '\0';
}

static TZrBool backend_aot_generic_equality_can_read_scalar_operands(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 instructionIndex) {
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;
    char leftPrimitiveKind;
    char rightPrimitiveKind;

    if (instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_bool_result_can_skip_value_slot(
                functionIr, instruction->instruction.operandExtra, instructionIndex)) {
        return ZR_FALSE;
    }

    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];

    if (backend_aot_c_scalar_locals_bool_value_written_before(functionIr, leftSlot, instructionIndex) &&
        backend_aot_c_scalar_locals_bool_value_written_before(functionIr, rightSlot, instructionIndex)) {
        return ZR_TRUE;
    }
    if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot) &&
        backend_aot_c_scalar_locals_has_i64_slot(functionIr, rightSlot) &&
        backend_aot_c_scalar_locals_i64_written_before(functionIr, leftSlot, instructionIndex) &&
        backend_aot_c_scalar_locals_i64_written_before(functionIr, rightSlot, instructionIndex)) {
        return ZR_TRUE;
    }
    if (backend_aot_c_scalar_locals_has_u64_slot(functionIr, leftSlot) &&
        backend_aot_c_scalar_locals_has_u64_slot(functionIr, rightSlot) &&
        backend_aot_c_scalar_locals_u64_written_before(functionIr, leftSlot, instructionIndex) &&
        backend_aot_c_scalar_locals_u64_written_before(functionIr, rightSlot, instructionIndex)) {
        return ZR_TRUE;
    }
    if (backend_aot_c_scalar_locals_has_f64_slot(functionIr, leftSlot) &&
        backend_aot_c_scalar_locals_has_f64_slot(functionIr, rightSlot) &&
        backend_aot_c_scalar_locals_f64_written_before(functionIr, leftSlot, instructionIndex) &&
        backend_aot_c_scalar_locals_f64_written_before(functionIr, rightSlot, instructionIndex)) {
        return ZR_TRUE;
    }
    leftPrimitiveKind = backend_aot_primitive_scalar_operand_kind_written_before(
            functionIr, leftSlot, instructionIndex);
    rightPrimitiveKind = backend_aot_primitive_scalar_operand_kind_written_before(
            functionIr, rightSlot, instructionIndex);
    if (leftPrimitiveKind != '\0' &&
        rightPrimitiveKind != '\0' &&
        leftPrimitiveKind != rightPrimitiveKind) {
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_instruction_reads_bool_value_operand(const SZrAotExecIrFunction *functionIr,
                                                                const TZrInstruction *instruction,
                                                                TZrUInt32 instructionIndex,
                                                                TZrUInt32 stackSlot) {
    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
            if (instruction->instruction.operand.operand1[0] != stackSlot &&
                instruction->instruction.operand.operand1[1] != stackSlot) {
                return ZR_FALSE;
            }
            return (TZrBool)!backend_aot_generic_equality_can_read_scalar_operands(
                    functionIr, instruction, instructionIndex);
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == stackSlot &&
                             !(backend_aot_c_scalar_locals_bool_result_can_skip_value_slot(
                                       functionIr,
                                       instruction->instruction.operandExtra,
                                       instructionIndex) &&
                               backend_aot_c_scalar_locals_bool_value_written_before(
                                       functionIr,
                                       stackSlot,
                                       instructionIndex)));
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == stackSlot &&
                             !(backend_aot_c_scalar_locals_bool_result_can_skip_value_slot(
                                       functionIr,
                                       instruction->instruction.operandExtra,
                                       instructionIndex) &&
                               backend_aot_c_scalar_locals_bool_written_before(
                                       functionIr,
                                       stackSlot,
                                       instructionIndex)));
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_stack_copy_destination_has_upcoming_bool_value_operand(
        const SZrAotExecIrFunction *functionIr,
        const SZrFunction *function,
        TZrUInt32 instructionIndex,
        TZrUInt32 destinationSlot) {
    TZrUInt32 scanIndex;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        instructionIndex + 1u >= function->instructionsLength) {
        return ZR_FALSE;
    }

    for (scanIndex = instructionIndex + 1u; scanIndex < function->instructionsLength; scanIndex++) {
        const TZrInstruction *nextInstruction = &function->instructionsList[scanIndex];

        if (backend_aot_instruction_reads_bool_value_operand(functionIr,
                                                             nextInstruction,
                                                             scanIndex,
                                                             destinationSlot)) {
            return ZR_TRUE;
        }

        if (backend_aot_instruction_may_write_stack_slot(nextInstruction, destinationSlot)) {
            return ZR_FALSE;
        }
    }

    return ZR_FALSE;
}

/* 单函数入口根据真实 lowering 所需资源保留帧、根与析构，然后逐字节码发射。 */
void backend_aot_write_c_function_body(FILE *file,
                                       SZrState *state,
                                       const SZrAotFunctionTable *functionTable,
                                       const SZrAotExecIrModule *module,
                                       const SZrAotFunctionEntry *entry,
                                       const SZrAotWriterOptions *options, SZrAotUnsupportedReport *report) {
    TZrUInt32 instructionIndex;
    TZrBool publishExports;
    TZrBool requireFullAot;
    TZrBool needsFrameCleanup;
    TZrBool includeFrameDescriptor;
    TZrBool needsGcRootFrame;
    TZrBool needsReferenceLocalRootFrame;
    TZrBool needsSkipDropSlot;
    TZrUInt32 *callableSlotFunctionIndices;
    const SZrAotExecIrFunction *functionIr = ZR_NULL;

    if (file == ZR_NULL || entry == ZR_NULL || entry->function == ZR_NULL) {
        return;
    }

    publishExports = entry->flatIndex == ZR_AOT_FUNCTION_TREE_ROOT_INDEX &&
                     entry->function->exportedVariableLength > 0;
    requireFullAot = backend_aot_option_require_full_aot(options);
    if (module != ZR_NULL) {
        functionIr = backend_aot_exec_ir_find_function(module, entry->flatIndex);
    }
    /* 帧描述符的省略证明与析构、GC 根、导出发布相互依赖，先完成这些判定。 */
    needsFrameCleanup = backend_aot_c_frame_cleanup_would_emit_for_function(state, functionIr);
    includeFrameDescriptor = backend_aot_c_function_body_needs_frame_descriptor(
            module, functionIr, entry->function, publishExports, needsFrameCleanup);
    needsGcRootFrame = (TZrBool)(backend_aot_c_method_metadata_count_gc_roots(state, functionIr) > 0u);
    needsReferenceLocalRootFrame = backend_aot_c_reference_locals_has_locals(functionIr);
    needsSkipDropSlot = (TZrBool)(
            needsFrameCleanup ||
            backend_aot_c_value_semir_needs_skip_drop_slot(module, functionIr));

    /* A local label can resume this function only. The runtime returns false
     * to the existing failure epilogue when the handler belongs to a caller. */
    fprintf(file, "#define ZR_AOT_ARITH_FAULT(kind) do { ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_RaiseArithmeticFault(state, %s, kind, &zr_aot_next_instruction)); goto zr_aot_fn_%u_dispatch; } while (0)\n",
            includeFrameDescriptor ? "&frame" : "ZR_NULL", (unsigned)entry->flatIndex);
    fprintf(file, "static TZrInt64 zr_aot_fn_%u(struct SZrState *state) {\n", (unsigned)entry->flatIndex);
    if (includeFrameDescriptor) {
        fprintf(file, "    ZrAotGeneratedFrame frame = {0};\n");
    }
    fprintf(file, "    const TZrUInt32 zr_aot_function_index = %uu;\n", (unsigned)entry->flatIndex);
    fprintf(file,
            "    const ZrAotGeneratedFrame *zr_aot_failure_frame = %s;\n",
            includeFrameDescriptor ? "&frame" : "ZR_NULL");
    fprintf(file, "    TZrInt64 zr_aot_return_value = 0;\n");
    if (needsFrameCleanup) {
        fprintf(file, "    TZrBool zr_aot_frame_started = ZR_FALSE;\n");
    }
    if (needsSkipDropSlot) {
        fprintf(file, "    TZrUInt32 zr_aot_skip_drop_slot = ZR_AOT_RUNTIME_RESUME_FALLTHROUGH;\n");
    }
    if (needsReferenceLocalRootFrame) {
        backend_aot_write_c_reference_local_root_frame_declaration(file);
    }
    backend_aot_write_c_frame_setup(file,
                                    functionIr != ZR_NULL ? &functionIr->frameLayout : ZR_NULL,
                                    entry->flatIndex,
                                    publishExports,
                                    includeFrameDescriptor,
                                    needsGcRootFrame);
    if (needsFrameCleanup) {
        fprintf(file, "    zr_aot_frame_started = ZR_TRUE;\n");
    }
    if (functionIr != ZR_NULL) {
        backend_aot_write_c_scalar_locals(file, functionIr);
        backend_aot_write_c_reference_locals(file, functionIr);
        if (needsReferenceLocalRootFrame) {
            backend_aot_write_c_reference_local_root_frame_push(file, functionIr);
        }
        backend_aot_write_c_value_semir_for_function(file, state, module, functionIr, &functionIr->frameLayout);
    }
    backend_aot_write_c_dispatch_loop(file, entry->flatIndex, entry->function->instructionsLength);
    /* A failed runtime helper may have left a handler in this frame.
     * The dispatch loop above declares the label and index this macro uses. */
    if (entry->function->exceptionHandlerCount > 0 && entry->function->instructionsLength > 0) {
        fprintf(file, "#undef ZR_AOT_ARITH_RESUME\n"
                "#define ZR_AOT_ARITH_RESUME() do { if (ZrLibrary_AotRuntime_TakeArithmeticResume(&frame, &zr_aot_next_instruction)) goto zr_aot_fn_%u_dispatch; } while (0)\n",
                (unsigned)entry->flatIndex);
    }
    callableSlotFunctionIndices = backend_aot_allocate_callable_slot_function_indices(state, entry->function);

    for (instructionIndex = 0; instructionIndex < entry->function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &entry->function->instructionsList[instructionIndex];
        TZrUInt32 destinationSlot = instruction->instruction.operandExtra;
        TZrUInt32 operandA1 = instruction->instruction.operand.operand1[0];
        TZrUInt32 operandB1 = instruction->instruction.operand.operand1[1];
        TZrInt32 operandA2 = instruction->instruction.operand.operand2[0];

        fprintf(file, "zr_aot_fn_%u_ins_%u:\n", (unsigned)entry->flatIndex, (unsigned)instructionIndex);
        /* 已链接的调用点必须先校验运行时目标契约，再让该指令走标量/通用 lowering。 */
        if (entry->function->callBindingInstructionMap != ZR_NULL) {
            fprintf(file, "    frame.currentInstructionIndex = %u;\n", (unsigned)instructionIndex);
        }
        if (entry->function->callBindingInstructionMap != ZR_NULL &&
            instructionIndex < entry->function->callBindingInstructionMapLength &&
            entry->function->callBindingInstructionMap[instructionIndex] != 0u) {
            backend_aot_write_c_begin_instruction(file, instructionIndex,
                    backend_aot_c_step_flags_for_instruction(entry->function, instruction));
            TZrUInt32 cacheIndex = entry->function->callBindingInstructionMap[instructionIndex] - 1u;
            if (cacheIndex < entry->function->callSiteCacheLength &&
                entry->function->callSiteCaches[cacheIndex].kind == ZR_FUNCTION_CALLSITE_CACHE_KIND_KNOWN_CALL) {
                /* The captured slot holds the module, not its exported closure. CallStackValue
                 * prepares the linked target exactly once, after checking the deopt site. */
                if (entry->function->callSiteCaches[cacheIndex].binding.contract.ownerTypeToken == 0u &&
                    compiler_native_call_binding_is_provider_known_call(entry->function, instructionIndex)) {
                    const SZrAotExecIrInstruction *site =
                            backend_aot_find_exec_ir_instruction(module, functionIr, instructionIndex);
                    TZrUInt32 deoptId = site != ZR_NULL ? site->deoptId : ZR_RUNTIME_SEMIR_DEOPT_ID_NONE;
                    fprintf(file, "    /* zr_aot_guarded_native_provider_call */\n"
                            "    ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_ValidateDynamicDeoptBridge("
                            "state, &frame, %u, \"native provider call\"));\n", (unsigned)deoptId);
                    backend_aot_write_c_direct_function_call(file, functionIr, destinationSlot, operandA1, operandB1);
                    backend_aot_write_c_gc_safepoint(file, "    ", "zr_aot_gc_safepoint_call");
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices, entry->function,
                            destinationSlot, ZR_AOT_INVALID_FUNCTION_INDEX);
                    continue;
                }
                fprintf(file, "    ZR_AOT_C_GUARD(ZrCore_CallBinding_TryPrepareKnownCall(state, frame.function, %u, "
                        "&frame.slotBase[%u].value, &state->lastCallBindingError));\n",
                        (unsigned)instructionIndex, (unsigned)operandA1);
            }
        }
        fprintf(file, "    /* opcode=%u extra=%u op1a=%u op1b=%u op2=%d */\n",
                (unsigned)instruction->instruction.operationCode,
                (unsigned)destinationSlot,
                (unsigned)operandA1,
                (unsigned)operandB1,
                (int)operandA2);
        if (backend_aot_try_write_c_scalar_semir_for_exec_instruction(file,
                                                                      module,
                                                                      functionIr,
                                                                      instruction,
                                                                      instructionIndex)) {
            backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                         entry->function,
                                                         destinationSlot,
                                                         ZR_AOT_INVALID_FUNCTION_INDEX);
            continue;
        }

        switch (instruction->instruction.operationCode) {
            /* 常量先尝试稳定 callable；值槽省略只用于已证明的局部短链。 */
            case ZR_INSTRUCTION_ENUM(GET_CONSTANT):
            {
                TZrUInt32 callableFunctionIndex = ZR_AOT_INVALID_FUNCTION_INDEX;

                if (backend_aot_resolve_callable_constant_function_index(functionTable,
                                                                        state,
                                                                        entry->function,
                                                                        operandA2,
                                                                        &callableFunctionIndex)) {
                    backend_aot_write_c_direct_callable_constant(file,
                                                                 destinationSlot,
                                                                 (TZrUInt32)operandA2,
                                                                 callableFunctionIndex);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 callableFunctionIndex);
                } else if (backend_aot_c_constant_requires_materialization(state, entry->function, operandA2)) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_callable_constant_materialization(file,
                                                                                      destinationSlot,
                                                                                      (TZrUInt32)operandA2);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                } else if (backend_aot_c_constant_can_emit_immediate(entry->function, operandA2) ||
                           backend_aot_c_null_constant_consumed_by_local_stack_copy_logical_not(
                                   functionIr, destinationSlot, instructionIndex) ||
                           backend_aot_c_null_constant_consumed_by_local_stack_copy_jump_if(
                                   functionIr, destinationSlot, instructionIndex) ||
                           backend_aot_c_string_constant_consumed_by_local_logical_not(
                                   functionIr, destinationSlot, instructionIndex, ZR_NULL) ||
                           backend_aot_c_string_constant_consumed_by_local_jump_if(
                                   functionIr, destinationSlot, instructionIndex, ZR_NULL) ||
                           backend_aot_c_string_constant_consumed_by_local_stack_copy_logical_not(
                                   functionIr, destinationSlot, instructionIndex, ZR_NULL) ||
                           backend_aot_c_string_constant_consumed_by_local_stack_copy_jump_if(
                                   functionIr, destinationSlot, instructionIndex, ZR_NULL)) {
                    backend_aot_write_c_direct_primitive_constant(
                            file, functionIr, destinationSlot, instructionIndex,
                            backend_aot_c_get_constant_value(entry->function, operandA2));
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                } else {
                    backend_aot_write_c_direct_constant_copy(file, destinationSlot, (TZrUInt32)operandA2);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                }
                break;
            }
            case ZR_INSTRUCTION_ENUM(SET_CONSTANT):
                backend_aot_write_c_direct_set_constant(file, destinationSlot, (TZrUInt32)operandA2);
                break;
            case ZR_INSTRUCTION_ENUM(CREATE_CLOSURE):
            {
                TZrUInt32 callableFunctionIndex = ZR_AOT_INVALID_FUNCTION_INDEX;
                TZrUInt32 closureCaptureCount = instruction->instruction.operand.operand1[1];

                if (backend_aot_resolve_callable_constant_function_index(functionTable,
                                                                         state,
                                                                         entry->function,
                                                                         (TZrInt32)operandA1,
                                                                         &callableFunctionIndex)) {
                    if (closureCaptureCount == 0) {
                        backend_aot_write_c_direct_callable_constant(file,
                                                                     destinationSlot,
                                                                     operandA1,
                                                                     callableFunctionIndex);
                        backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                     entry->function,
                                                                     destinationSlot,
                                                                     callableFunctionIndex);
                    } else {
                        backend_aot_write_c_create_closure(file, destinationSlot, operandA1);
                        backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                     entry->function,
                                                                     destinationSlot,
                                                                     callableFunctionIndex);
                    }
                } else {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_create_closure_materialization(file,
                                                                                   destinationSlot,
                                                                                   operandA1,
                                                                                   closureCaptureCount);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                }
                break;
            }
            case ZR_INSTRUCTION_ENUM(GET_CLOSURE):
                backend_aot_write_c_get_closure_value(file, destinationSlot, (TZrUInt32)operandA2);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(GET_GLOBAL):
                backend_aot_write_c_direct_get_global(file, destinationSlot);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(GET_SUB_FUNCTION):
            {
                TZrUInt32 callableFunctionIndex = ZR_AOT_INVALID_FUNCTION_INDEX;
                SZrFunction *childFunction = ZR_NULL;

                if (entry->function->childFunctionList != ZR_NULL && operandA1 < entry->function->childFunctionLength) {
                    childFunction = &entry->function->childFunctionList[operandA1];
                    callableFunctionIndex = backend_aot_find_function_table_index(functionTable, childFunction);
                }
                if (childFunction != ZR_NULL &&
                    callableFunctionIndex != ZR_AOT_INVALID_FUNCTION_INDEX &&
                    childFunction->closureValueLength == 0) {
                    backend_aot_write_c_direct_get_sub_function(file,
                                                                destinationSlot,
                                                                operandA1,
                                                                callableFunctionIndex);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 callableFunctionIndex);
                } else if (childFunction != ZR_NULL) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_get_sub_function_materialization(file,
                                                                                    destinationSlot,
                                                                                    operandA1,
                                                                                    childFunction->closureValueLength);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                } else {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_get_sub_function_materialization(file, destinationSlot, operandA1, 0);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                }
                break;
            }
            case ZR_INSTRUCTION_ENUM(CREATE_OBJECT):
                backend_aot_write_c_direct_create_object(file, destinationSlot);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(CREATE_ARRAY):
                backend_aot_write_c_direct_create_array(file, destinationSlot, (TZrUInt32)operandA2);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SET_CLOSURE):
                backend_aot_write_c_set_closure_value(file, destinationSlot, (TZrUInt32)operandA2);
                break;
            case ZR_INSTRUCTION_ENUM(GETUPVAL):
                backend_aot_write_c_get_closure_value(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SETUPVAL):
                backend_aot_write_c_set_closure_value(file, destinationSlot, operandA1);
                break;
            case ZR_INSTRUCTION_ENUM(NOP):
                break;
            case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL):
                if (backend_aot_c_reset_null_consumed_by_local_logical_not(
                            functionIr, destinationSlot, instructionIndex)) {
                    backend_aot_write_c_reset_stack_null_local_logical_not_skip(file, destinationSlot);
                } else if (backend_aot_c_reset_null_consumed_by_local_stack_copy_logical_not(
                            functionIr, destinationSlot, instructionIndex)) {
                    backend_aot_write_c_reset_null_stack_copy_local_logical_not_reset_skip(file, destinationSlot);
                } else if (backend_aot_c_reset_null_consumed_by_local_stack_copy_jump_if(
                                   functionIr, destinationSlot, instructionIndex)) {
                    backend_aot_write_c_reset_null_stack_copy_local_jump_if_reset_skip(file, destinationSlot);
                } else if (backend_aot_c_reset_null_consumed_by_local_jump_if(functionIr,
                                                                              destinationSlot,
                                                                              instructionIndex)) {
                    backend_aot_write_c_reset_stack_null_local_jump_if_skip(file, destinationSlot);
                } else if (backend_aot_c_scalar_locals_reset_can_skip_value_slot(
                            functionIr, destinationSlot, instructionIndex)) {
                    backend_aot_write_c_reset_stack_null_scalar_local_skip(file, destinationSlot);
                } else {
                    backend_aot_write_c_direct_reset_stack_null(file, destinationSlot);
                }
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(CREATE_INLINE_ARRAY):
                backend_aot_write_c_direct_create_inline_array(
                        file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(BIND_INLINE_ARRAY_ELEMENT_PLACE):
                backend_aot_write_c_direct_bind_inline_array_element_place(
                        file, destinationSlot, operandA1, operandB1);
                break;
            case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2):
                if (backend_aot_c_scalar_locals_reset2_can_skip_value_slots(
                            functionIr, destinationSlot, operandA1, instructionIndex)) {
                    backend_aot_write_c_reset_stack_null2_scalar_local_skip(file, destinationSlot, operandA1);
                } else {
                    backend_aot_write_c_direct_reset_stack_null2(file, destinationSlot, operandA1);
                }
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             operandA1,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            /* 复制可能承载调用实参或所有权来源，相关边界必须保持值槽物化。 */
            case ZR_INSTRUCTION_ENUM(GET_STACK):
            case ZR_INSTRUCTION_ENUM(SET_STACK):
            {
                TZrBool destinationIsNextCallCallable;
                TZrBool destinationIsNextOwnershipSource;
                TZrUInt32 sourceSlot;

                if (backend_aot_try_write_c_value_semir_for_exec_instruction(file,
                                                                             state,
                                                                               module,
                                                                               functionIr,
                                                                               instructionIndex,
                                                                               ZR_AOT_INVALID_FUNCTION_INDEX,
                                                                              requireFullAot,
                                                                              ZR_FALSE)) {
                    break;
                }
                sourceSlot = (TZrUInt32)operandA2;
                destinationIsNextCallCallable = backend_aot_stack_copy_destination_is_next_call_callable(
                        module,
                        functionIr,
                        entry->function,
                        instructionIndex,
                        destinationSlot);
                destinationIsNextOwnershipSource =
                        backend_aot_c_scalar_stack_copy_destination_is_next_ownership_source(
                                entry->function,
                                instructionIndex,
                                destinationSlot);
                if (backend_aot_c_reset_null_stack_copy_consumed_by_local_logical_not(
                            functionIr, destinationSlot, instructionIndex)) {
                    backend_aot_write_c_reset_null_stack_copy_local_logical_not_skip(
                            file, destinationSlot, sourceSlot);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                    break;
                }
                if (backend_aot_c_reset_null_stack_copy_consumed_by_local_jump_if(
                            functionIr, destinationSlot, instructionIndex)) {
                    backend_aot_write_c_reset_null_stack_copy_local_jump_if_skip(
                            file, destinationSlot, sourceSlot);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                    break;
                }
                if (backend_aot_c_null_constant_stack_copy_consumed_by_local_logical_not(
                            functionIr, destinationSlot, instructionIndex)) {
                    backend_aot_write_c_null_constant_stack_copy_local_logical_not_skip(
                            file, destinationSlot, sourceSlot);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                    break;
                }
                if (backend_aot_c_null_constant_stack_copy_consumed_by_local_jump_if(
                            functionIr, destinationSlot, instructionIndex)) {
                    backend_aot_write_c_null_constant_stack_copy_local_jump_if_skip(
                            file, destinationSlot, sourceSlot);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                    break;
                }
                if (backend_aot_c_string_constant_stack_copy_consumed_by_local_logical_not(
                            functionIr, destinationSlot, instructionIndex, ZR_NULL)) {
                    backend_aot_write_c_string_constant_stack_copy_local_logical_not_skip(
                            file, destinationSlot, sourceSlot);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                    break;
                }
                if (backend_aot_c_string_constant_stack_copy_consumed_by_local_jump_if(
                            functionIr, destinationSlot, instructionIndex, ZR_NULL)) {
                    backend_aot_write_c_string_constant_stack_copy_local_jump_if_skip(
                            file, destinationSlot, sourceSlot);
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                    break;
                }
                if (!destinationIsNextCallCallable && !destinationIsNextOwnershipSource &&
                    backend_aot_try_write_c_scalar_stack_copy(file,
                                                              functionIr,
                                                              destinationSlot,
                                                              sourceSlot,
                                                              instructionIndex,
                                                              (TZrBool)(backend_aot_stack_copy_destination_is_next_call_argument(
                                                                                module,
                                                                                functionIr,
                                                                                entry->function,
                                                                                instructionIndex,
                                                                                destinationSlot) ||
                                         backend_aot_stack_copy_destination_has_upcoming_bool_value_operand(
                                                 functionIr,
                                                 entry->function,
                                                 instructionIndex,
                                                 destinationSlot)))) {
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                    break;
                }
                backend_aot_write_c_direct_stack_copy(file,
                                                      functionIr,
                                                      destinationSlot,
                                                      sourceSlot,
                                                      instructionIndex,
                                                      (TZrBool)(instruction->instruction.operationCode ==
                                                                ZR_INSTRUCTION_ENUM(GET_STACK)),
                                                      (TZrBool)(destinationIsNextCallCallable ||
                                                                destinationIsNextOwnershipSource));
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             backend_aot_get_callable_slot_function_index(
                                                                     callableSlotFunctionIndices,
                                                                     entry->function,
                                                                     sourceSlot));
                break;
            }
            case ZR_INSTRUCTION_ENUM(ADD_INT):
            case ZR_INSTRUCTION_ENUM(ADD_INT_PLAIN_DEST):
                backend_aot_write_c_direct_add_int(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_INT_CONST):
            case ZR_INSTRUCTION_ENUM(ADD_INT_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_add_int_const(file, entry->function, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED):
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_PLAIN_DEST):
                backend_aot_write_c_direct_add_signed(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_add_signed_const(
                        file, functionIr, entry->function, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST):
                backend_aot_write_c_direct_add_signed_load_const(file,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 instruction->instruction.operand.operand0[0],
                                                                 instruction->instruction.operand.operand0[1],
                                                                 operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST):
                backend_aot_write_c_direct_add_signed_load_stack_const(file,
                                                                       entry->function,
                                                                       destinationSlot,
                                                                       instruction->instruction.operand.operand0[0],
                                                                       instruction->instruction.operand.operand0[1],
                                                                       operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK):
                backend_aot_write_c_direct_add_signed_load_stack(file,
                                                                 destinationSlot,
                                                                 instruction->instruction.operand.operand0[0],
                                                                 instruction->instruction.operand.operand0[1]);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST):
                backend_aot_write_c_direct_add_signed_load_stack_load_const(file,
                                                                            entry->function,
                                                                            destinationSlot,
                                                                            instruction->instruction.operand.operand0[0],
                                                                            instruction->instruction.operand.operand0[1],
                                                                            instruction->instruction.operand.operand0[2],
                                                                            operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_PLAIN_DEST):
                backend_aot_write_c_direct_add_unsigned(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_add_unsigned_const(file, entry->function, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUB_INT):
            case ZR_INSTRUCTION_ENUM(SUB_INT_PLAIN_DEST):
                backend_aot_write_c_direct_sub_int(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUB_INT_CONST):
            case ZR_INSTRUCTION_ENUM(SUB_INT_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_sub_int_const(file, entry->function, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUB_SIGNED):
            case ZR_INSTRUCTION_ENUM(SUB_SIGNED_PLAIN_DEST):
                backend_aot_write_c_direct_sub_signed(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_sub_signed_const(
                        file, functionIr, entry->function, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST):
                backend_aot_write_c_direct_sub_signed_load_const(file,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 instruction->instruction.operand.operand0[0],
                                                                 instruction->instruction.operand.operand0[1],
                                                                 operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST):
                backend_aot_write_c_direct_sub_signed_load_stack_const(file,
                                                                       entry->function,
                                                                       destinationSlot,
                                                                       instruction->instruction.operand.operand0[0],
                                                                       instruction->instruction.operand.operand0[1],
                                                                       operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_PLAIN_DEST):
                backend_aot_write_c_direct_sub_unsigned(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_sub_unsigned_const(file, entry->function, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD):
            case ZR_INSTRUCTION_ENUM(ADD_STRING):
                backend_aot_write_c_direct_add(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_FLOAT_CONST):
            case ZR_INSTRUCTION_ENUM(MUL_FLOAT_CONST):
                backend_aot_write_c_direct_float_const(file, entry->function, destinationSlot, operandA1, operandB1,
                        instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(MUL_FLOAT_CONST));
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices, entry->function,
                        destinationSlot, ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_FLOAT):
                backend_aot_write_c_direct_add_float(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUB):
                backend_aot_write_c_direct_sub(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUB_FLOAT):
                backend_aot_write_c_direct_sub_float(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MUL):
                backend_aot_write_c_direct_mul(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED):
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED_PLAIN_DEST):
                backend_aot_write_c_direct_mul_signed(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_mul_signed_const(
                        file, functionIr, entry->function, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST):
                backend_aot_write_c_direct_mul_signed_load_const(file,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 instruction->instruction.operand.operand0[0],
                                                                 instruction->instruction.operand.operand0[1],
                                                                 operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST):
                backend_aot_write_c_direct_mul_signed_load_stack_const(file,
                                                                       entry->function,
                                                                       destinationSlot,
                                                                       instruction->instruction.operand.operand0[0],
                                                                       instruction->instruction.operand.operand0[1],
                                                                       operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK):
                backend_aot_write_c_direct_mul_signed_load_stack(file,
                                                                 destinationSlot,
                                                                 instruction->instruction.operand.operand0[0],
                                                                 instruction->instruction.operand.operand0[1]);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_PLAIN_DEST):
                backend_aot_write_c_direct_mul_unsigned(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_mul_unsigned_const(file, entry->function, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MUL_FLOAT):
                backend_aot_write_c_direct_mul_float(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(DIV):
                backend_aot_write_c_direct_div(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(DIV_SIGNED):
                backend_aot_write_c_direct_div_signed(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_div_signed_const(
                        file, functionIr, entry->function, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST):
                backend_aot_write_c_direct_div_signed_load_const(file,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 instruction->instruction.operand.operand0[0],
                                                                 instruction->instruction.operand.operand0[1],
                                                                 operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST):
                backend_aot_write_c_direct_div_signed_load_stack_const(file,
                                                                       entry->function,
                                                                       destinationSlot,
                                                                       instruction->instruction.operand.operand0[0],
                                                                       instruction->instruction.operand.operand0[1],
                                                                       operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(DIV_UNSIGNED):
                backend_aot_write_c_direct_div_unsigned(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(DIV_UNSIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(DIV_UNSIGNED_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_div_unsigned_const(file, entry->function, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(DIV_FLOAT):
                backend_aot_write_c_direct_div_float(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MOD):
                backend_aot_write_c_direct_mod(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MOD_SIGNED):
                backend_aot_write_c_direct_mod_signed(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_mod_signed_const(
                        file, functionIr, entry->function, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST):
                backend_aot_write_c_direct_add_signed_mod_const(file,
                                                                entry->function,
                                                                destinationSlot,
                                                                instruction->instruction.operand.operand0[0],
                                                                instruction->instruction.operand.operand0[1],
                                                                operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST):
                backend_aot_write_c_direct_mod_signed_load_const(file,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 instruction->instruction.operand.operand0[0],
                                                                 instruction->instruction.operand.operand0[1],
                                                                 operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST):
                backend_aot_write_c_direct_mod_signed_load_stack_const(file,
                                                                       entry->function,
                                                                       destinationSlot,
                                                                       instruction->instruction.operand.operand0[0],
                                                                       instruction->instruction.operand.operand0[1],
                                                                       operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MOD_UNSIGNED):
                backend_aot_write_c_direct_mod_unsigned(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MOD_UNSIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(MOD_UNSIGNED_CONST_PLAIN_DEST):
                backend_aot_write_c_direct_mod_unsigned_const(file, entry->function, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MOD_FLOAT):
                backend_aot_write_c_direct_mod_float(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(NEG):
                backend_aot_write_c_direct_neg(file, functionIr, destinationSlot, operandA1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(NEG_SIGNED):
                backend_aot_write_c_direct_neg_signed(file, functionIr, destinationSlot, operandA1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(NEG_FLOAT):
                backend_aot_write_c_direct_neg_float(file, functionIr, destinationSlot, operandA1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(POW):
                backend_aot_write_c_direct_pow(file, functionIr, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(POW_SIGNED):
                backend_aot_write_c_direct_pow_signed(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(POW_UNSIGNED):
                backend_aot_write_c_direct_pow_unsigned(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(POW_FLOAT):
                backend_aot_write_c_direct_pow_float(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SHIFT_LEFT):
                backend_aot_write_c_direct_shift_left(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SHIFT_LEFT_INT):
                backend_aot_write_c_direct_shift_left_int(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT):
                backend_aot_write_c_direct_shift_right(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT_INT):
                backend_aot_write_c_direct_shift_right_int(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
                backend_aot_write_c_direct_logical_not(file, functionIr, destinationSlot, operandA1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):
                backend_aot_write_c_direct_logical_not_bool(file, functionIr, destinationSlot, operandA1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TYPEOF):
                backend_aot_write_c_direct_typeof(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_BOOL):
                backend_aot_write_c_direct_to_bool(file, functionIr, destinationSlot, operandA1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_UINT):
                backend_aot_write_c_direct_to_uint(file, functionIr, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_FLOAT):
                backend_aot_write_c_direct_to_float(file, functionIr, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_FLOAT_SIGNED):
                backend_aot_write_c_direct_to_float_signed(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_FLOAT_UNSIGNED):
                backend_aot_write_c_direct_to_float_unsigned(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_INT_FLOAT):
                backend_aot_write_c_direct_to_int_float(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_INT_UNSIGNED):
                backend_aot_write_c_direct_to_int_unsigned(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_UINT_FLOAT):
                backend_aot_write_c_direct_to_uint_float(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_UINT_SIGNED):
                backend_aot_write_c_direct_to_uint_signed(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_STRING):
                backend_aot_write_c_direct_to_string(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_STRUCT):
                backend_aot_write_c_direct_to_struct(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TO_OBJECT):
                backend_aot_write_c_direct_to_object(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
                backend_aot_write_c_direct_logical_equal(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL):
                backend_aot_write_c_direct_logical_equal_bool(file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL):
                backend_aot_write_c_direct_logical_not_equal_bool(file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_SIGNED):
                backend_aot_write_c_direct_logical_equal_signed(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_SIGNED):
                backend_aot_write_c_direct_logical_not_equal_signed(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_UNSIGNED):
                backend_aot_write_c_direct_logical_equal_unsigned(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_UNSIGNED):
                backend_aot_write_c_direct_logical_not_equal_unsigned(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_FLOAT):
                backend_aot_write_c_direct_logical_equal_float(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_FLOAT):
                backend_aot_write_c_direct_logical_not_equal_float(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_STRING):
                backend_aot_write_c_direct_logical_equal_string(file,
                                                                functionIr,
                                                                destinationSlot,
                                                                operandA1,
                                                                operandB1,
                                                                instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_STRING):
                backend_aot_write_c_direct_logical_not_equal_string(file,
                                                                    functionIr,
                                                                    destinationSlot,
                                                                    operandA1,
                                                                    operandB1,
                                                                    instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_AND):
                backend_aot_write_c_direct_logical_and(file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_OR):
                backend_aot_write_c_direct_logical_or(file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_SIGNED):
                backend_aot_write_c_direct_logical_greater_signed(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_UNSIGNED):
                backend_aot_write_c_direct_logical_greater_unsigned(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_FLOAT):
                backend_aot_write_c_direct_logical_greater_float(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_SIGNED):
                backend_aot_write_c_direct_logical_less_signed(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_UNSIGNED):
                backend_aot_write_c_direct_logical_less_unsigned(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_FLOAT):
                backend_aot_write_c_direct_logical_less_float(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_SIGNED):
                backend_aot_write_c_direct_logical_greater_equal_signed(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_UNSIGNED):
                backend_aot_write_c_direct_logical_greater_equal_unsigned(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_FLOAT):
                backend_aot_write_c_direct_logical_greater_equal_float(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_SIGNED):
                backend_aot_write_c_direct_logical_less_equal_signed(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_UNSIGNED):
                backend_aot_write_c_direct_logical_less_equal_unsigned(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_FLOAT):
                backend_aot_write_c_direct_logical_less_equal_float(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(BITWISE_NOT):
                backend_aot_write_c_direct_bitwise_not(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(BITWISE_AND):
                backend_aot_write_c_direct_bitwise_and(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(BITWISE_OR):
                backend_aot_write_c_direct_bitwise_or(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(BITWISE_XOR):
                backend_aot_write_c_direct_bitwise_xor(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_LEFT):
                backend_aot_write_c_direct_bitwise_shift_left(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_RIGHT):
                backend_aot_write_c_direct_bitwise_shift_right(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_META_CALL_NO_ARGS):
                backend_aot_write_c_meta_call(file, functionIr, destinationSlot, operandA1, 0);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_META_CALL_CACHED):
                backend_aot_write_c_meta_call(file,
                                              functionIr,
                                              destinationSlot,
                                              operandA1,
                                              backend_aot_get_callsite_cache_argument_count(
                                                      entry->function,
                                                      operandB1,
                                                      ZR_FUNCTION_CALLSITE_CACHE_KIND_META_CALL));
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_NO_ARGS):
                backend_aot_write_c_meta_call(file, functionIr, destinationSlot, operandA1, 0);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                backend_aot_write_c_tail_return(file, destinationSlot, publishExports);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_CACHED):
                backend_aot_write_c_meta_call(file,
                                              functionIr,
                                              destinationSlot,
                                              operandA1,
                                              backend_aot_get_callsite_cache_argument_count(
                                                      entry->function,
                                                      operandB1,
                                                      ZR_FUNCTION_CALLSITE_CACHE_KIND_META_TAIL_CALL));
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                backend_aot_write_c_tail_return(file, destinationSlot, publishExports);
                break;
            case ZR_INSTRUCTION_ENUM(META_CALL):
            case ZR_INSTRUCTION_ENUM(META_TAIL_CALL):
                backend_aot_write_c_meta_call(file, functionIr, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(META_TAIL_CALL)) {
                    backend_aot_write_c_tail_return(file, destinationSlot, publishExports);
                }
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_NO_ARGS):
                backend_aot_write_c_dynamic_function_call(file, functionIr, destinationSlot, operandA1, 0, ZR_RUNTIME_SEMIR_DEOPT_ID_NONE, ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE);
                backend_aot_write_c_gc_safepoint(file, "    ", "zr_aot_gc_safepoint_call");
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_CACHED):
                backend_aot_write_c_dynamic_function_call(file,
                                                          functionIr,
                                                          destinationSlot,
                                                           operandA1,
                                                           backend_aot_get_callsite_cache_argument_count(
                                                                    entry->function,
                                                                    operandB1,
                                                                    ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_CALL),
                                                            ZR_RUNTIME_SEMIR_DEOPT_ID_NONE,
                                                            operandB1 < entry->function->callSiteCacheLength &&
                                                                    ZR_FUNCTION_CALLSITE_CACHE_HAS_OPTIONAL_RECEIVER(
                                                                            entry->function->callSiteCaches[operandB1].kind)
                                                                    ? operandB1 : ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE);
                backend_aot_write_c_gc_safepoint(file, "    ", "zr_aot_gc_safepoint_call");
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_NO_ARGS):
                backend_aot_write_c_dynamic_function_call(file, functionIr, destinationSlot, operandA1, 0, ZR_RUNTIME_SEMIR_DEOPT_ID_NONE, ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE);
                backend_aot_write_c_gc_safepoint(file, "    ", "zr_aot_gc_safepoint_call");
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_CACHED):
                backend_aot_write_c_dynamic_function_call(file,
                                                          functionIr,
                                                          destinationSlot,
                                                           operandA1,
                                                           backend_aot_get_callsite_cache_argument_count(
                                                                    entry->function,
                                                                    operandB1,
                                                                    ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_TAIL_CALL),
                                                            ZR_RUNTIME_SEMIR_DEOPT_ID_NONE,
                                                            operandB1 < entry->function->callSiteCacheLength &&
                                                                    ZR_FUNCTION_CALLSITE_CACHE_HAS_OPTIONAL_RECEIVER(
                                                                            entry->function->callSiteCaches[operandB1].kind)
                                                                    ? operandB1 : ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE);
                backend_aot_write_c_gc_safepoint(file, "    ", "zr_aot_gc_safepoint_call");
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(META_GET):
                backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                backend_aot_write_c_unsupported_meta_value_access(file,
                                                                  "META_GET",
                                                                  destinationSlot,
                                                                  operandA1,
                                                                  operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(META_SET):
                backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                backend_aot_write_c_unsupported_meta_value_access(file,
                                                                  "META_SET",
                                                                  destinationSlot,
                                                                  operandA1,
                                                                  operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_META_GET_CACHED):
                backend_aot_write_c_bound_meta_get_cached(file,
                                                          destinationSlot,
                                                          operandA1,
                                                          operandB1,
                                                          ZR_FALSE);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_META_SET_CACHED):
                backend_aot_write_c_bound_meta_set_cached(file,
                                                          destinationSlot,
                                                          operandA1,
                                                          operandB1,
                                                          ZR_FALSE);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_META_GET_STATIC_CACHED):
                backend_aot_write_c_bound_meta_get_cached(file,
                                                          destinationSlot,
                                                          operandA1,
                                                          operandB1,
                                                          ZR_TRUE);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_META_SET_STATIC_CACHED):
                backend_aot_write_c_bound_meta_set_cached(file,
                                                          destinationSlot,
                                                          operandA1,
                                                          operandB1,
                                                          ZR_TRUE);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_MEMBER):
                fprintf(file,
                        "    ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_PropertyReferenceCreateMember(state, &frame, %u, %u, %u));\n",
                        (unsigned)destinationSlot,
                        (unsigned)operandA1,
                        (unsigned)operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_INDEX):
                fprintf(file,
                        "    ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_PropertyReferenceCreateIndex(state, &frame, %u, %u, %u));\n",
                        (unsigned)destinationSlot,
                        (unsigned)operandA1,
                        (unsigned)operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_LOCAL):
                fprintf(file,
                        "    ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_PropertyReferenceCreateLocal(state, &frame, %u, %u));\n",
                        (unsigned)destinationSlot,
                        (unsigned)operandA2);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(PROPERTY_REF_LOAD):
                fprintf(file,
                        "    ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_PropertyReferenceLoad(state, &frame, %u, %u));\n",
                        (unsigned)destinationSlot,
                        (unsigned)operandA2);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(PROPERTY_REF_STORE):
                fprintf(file,
                        "    ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_PropertyReferenceStore(state, &frame, %u, %u));\n",
                        (unsigned)destinationSlot,
                        (unsigned)operandA1);
                break;
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
                backend_aot_write_c_direct_logical_not_equal(
                        file, functionIr, destinationSlot, operandA1, operandB1, instructionIndex);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(OWN_UNIQUE):
                backend_aot_write_c_direct_own_unique(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(OWN_BORROW):
            case ZR_INSTRUCTION_ENUM(OWN_VIEW_SHARED):
                backend_aot_write_c_direct_own_borrow(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(OWN_LOAN):
            case ZR_INSTRUCTION_ENUM(OWN_VIEW_MUT):
                backend_aot_write_c_direct_own_loan(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(OWN_RETURN_LOAN):
                backend_aot_write_c_direct_own_return_loan(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(OWN_SHARE):
                backend_aot_write_c_direct_own_share(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(OWN_DEGRADE):
                backend_aot_write_c_direct_own_degrade(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(OWN_DETACH):
                backend_aot_write_c_direct_own_detach(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(OWN_WAKE):
                backend_aot_write_c_direct_own_wake(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(OWN_DROP):
                backend_aot_write_c_direct_own_drop(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(TRY):
                backend_aot_write_c_try(file, destinationSlot);
                break;
            case ZR_INSTRUCTION_ENUM(END_TRY):
                backend_aot_write_c_end_try(file, destinationSlot);
                break;
            case ZR_INSTRUCTION_ENUM(THROW):
                backend_aot_write_c_throw(file, entry->flatIndex, destinationSlot);
                break;
            case ZR_INSTRUCTION_ENUM(REQUIRE_NON_NULL):
                backend_aot_write_c_require_non_null(file, entry->flatIndex, destinationSlot);
                break;
            case ZR_INSTRUCTION_ENUM(CATCH):
                backend_aot_write_c_catch(file, destinationSlot);
                break;
            case ZR_INSTRUCTION_ENUM(END_FINALLY):
                backend_aot_write_c_end_finally(file, entry->flatIndex, destinationSlot);
                break;
            case ZR_INSTRUCTION_ENUM(SET_PENDING_RETURN):
                backend_aot_write_c_set_pending_return(file, entry->flatIndex, destinationSlot, (TZrUInt32)operandA2);
                break;
            case ZR_INSTRUCTION_ENUM(SET_PENDING_BREAK):
                backend_aot_write_c_set_pending_break(file, entry->flatIndex, (TZrUInt32)operandA2);
                break;
            case ZR_INSTRUCTION_ENUM(SET_PENDING_CONTINUE):
                backend_aot_write_c_set_pending_continue(file, entry->flatIndex, (TZrUInt32)operandA2);
                break;
            case ZR_INSTRUCTION_ENUM(GET_MEMBER):
            {
                TZrUInt32 deoptId = backend_aot_find_exec_ir_deopt_id(module, functionIr, instructionIndex);
                backend_aot_write_c_direct_get_member(file, destinationSlot, operandA1, operandB1, deoptId);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(OWN_INTO_GC_BOX):
                backend_aot_write_c_direct_own_into_gc_box(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(OWN_RETURN_TO_GC):
                backend_aot_write_c_direct_own_return_to_gc(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            }
            case ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT):
            {
                if (backend_aot_try_write_c_value_semir_for_exec_instruction(file,
                                                                             state,
                                                                               module,
                                                                               functionIr,
                                                                                instructionIndex,
                                                                                ZR_AOT_INVALID_FUNCTION_INDEX,
                                                                               requireFullAot,
                                                                               ZR_FALSE)) {
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                    break;
                }
                {
                    TZrUInt32 deoptId = backend_aot_find_exec_ir_deopt_id(module, functionIr, instructionIndex);
                    backend_aot_write_c_direct_get_member_slot(file, destinationSlot, operandA1, operandB1, deoptId);
                }
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            }
            case ZR_INSTRUCTION_ENUM(GET_BY_INDEX):
            {
                TZrUInt32 deoptId = backend_aot_find_exec_ir_deopt_id(module, functionIr, instructionIndex);
                backend_aot_write_c_direct_get_by_index(file, destinationSlot, operandA1, operandB1, deoptId);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            }
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT):
                backend_aot_write_c_direct_super_array_get_int(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_PLAIN_DEST):
                backend_aot_write_c_direct_super_array_get_int(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SET_MEMBER):
            {
                TZrUInt32 deoptId = backend_aot_find_exec_ir_deopt_id(module, functionIr, instructionIndex);
                if (backend_aot_c_slot_has_unescaped_new_owner(entry->function, operandA1, instructionIndex)) {
                    backend_aot_write_c_direct_set_member_new_owner_no_write_barrier(
                            file, destinationSlot, operandA1, operandB1, deoptId);
                } else {
                    backend_aot_write_c_direct_set_member(file, destinationSlot, operandA1, operandB1, deoptId);
                }
                break;
            }
            case ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT):
            {
                if (backend_aot_try_write_c_value_semir_for_exec_instruction(file,
                                                                             state,
                                                                               module,
                                                                               functionIr,
                                                                                instructionIndex,
                                                                                ZR_AOT_INVALID_FUNCTION_INDEX,
                                                                               requireFullAot,
                                                                               ZR_FALSE)) {
                    break;
                }
                {
                    TZrUInt32 deoptId = backend_aot_find_exec_ir_deopt_id(module, functionIr, instructionIndex);
                    if (backend_aot_c_slot_has_unescaped_new_owner(entry->function, operandA1, instructionIndex)) {
                        backend_aot_write_c_direct_set_member_slot_new_owner_no_write_barrier(
                                file, destinationSlot, operandA1, operandB1, deoptId);
                    } else {
                        backend_aot_write_c_direct_set_member_slot(file, destinationSlot, operandA1, operandB1, deoptId);
                    }
                }
                break;
            }
            case ZR_INSTRUCTION_ENUM(SET_BY_INDEX):
            {
                TZrUInt32 deoptId = backend_aot_find_exec_ir_deopt_id(module, functionIr, instructionIndex);
                if (backend_aot_c_slot_has_unescaped_new_owner(entry->function, operandA1, instructionIndex)) {
                    backend_aot_write_c_direct_set_by_index_new_owner_no_write_barrier(
                            file, destinationSlot, operandA1, operandB1, deoptId);
                } else {
                    backend_aot_write_c_direct_set_by_index(file, destinationSlot, operandA1, operandB1, deoptId);
                }
                break;
            }
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_BIND_ITEMS):
                backend_aot_write_c_direct_super_array_bind_items(file, destinationSlot, (TZrUInt32)operandA2);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_ITEMS):
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST):
                backend_aot_write_c_direct_super_array_get_int_bound_items(
                        file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT):
                if (backend_aot_c_slot_has_unescaped_new_owner(entry->function, operandA1, instructionIndex)) {
                    backend_aot_write_c_direct_super_array_set_int_new_owner_no_write_barrier(
                            file, destinationSlot, operandA1, operandB1);
                } else {
                    backend_aot_write_c_direct_super_array_set_int(file, destinationSlot, operandA1, operandB1);
                }
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT_ITEMS):
                backend_aot_write_c_direct_super_array_set_int_bound_items(
                        file, destinationSlot, operandA1, operandB1);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_ADD_INT):
                backend_aot_write_c_direct_super_array_add_int(file, destinationSlot, operandA1, operandB1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_ADD_INT4):
                backend_aot_write_c_direct_super_array_add_int4(file, operandA1, operandB1);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_ADD_INT4_CONST):
                backend_aot_write_c_direct_super_array_add_int4_const(file, entry->function, operandA1, operandB1);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_FILL_INT4_CONST):
                backend_aot_write_c_direct_super_array_fill_int4_const(file, entry->function, operandA1, operandB1, destinationSlot);
                break;
            case ZR_INSTRUCTION_ENUM(ITER_INIT):
            case ZR_INSTRUCTION_ENUM(DYN_ITER_INIT):
                backend_aot_write_c_direct_iter_init(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ITER_MOVE_NEXT):
            case ZR_INSTRUCTION_ENUM(DYN_ITER_MOVE_NEXT):
                backend_aot_write_c_direct_iter_move_next(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(ITER_CURRENT):
                backend_aot_write_c_direct_iter_current(file, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE):
            case ZR_INSTRUCTION_ENUM(SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE):
            {
                /* 融合保留下一条指令。解释器 DONE_SKIP(2) 与校验器 step 2 的目标都是 pc + offset + 2。 */
                TZrInt64 fusedTargetIndex =
                        (TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 2;
                if (fusedTargetIndex < 0 ||
                    (TZrUInt32)fusedTargetIndex >= entry->function->instructionsLength) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_instruction(file,
                                                                entry->flatIndex,
                                                                instructionIndex,
                                                                instruction->instruction.operationCode);
                } else {
                    TZrUInt32 targetInstructionIndex = (TZrUInt32)fusedTargetIndex;
                    backend_aot_write_c_direct_iter_move_next_jump_if_false(
                            file,
                            entry->flatIndex,
                            destinationSlot,
                            operandA1,
                            targetInstructionIndex,
                            backend_aot_target_is_back_edge(instructionIndex, targetInstructionIndex));
                }
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            }
            case ZR_INSTRUCTION_ENUM(JUMP):
                if ((TZrInt64)instructionIndex + (TZrInt64)operandA2 + 1 < 0 ||
                    (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)operandA2 + 1) >=
                            entry->function->instructionsLength) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_instruction(file,
                                                                entry->flatIndex,
                                                                instructionIndex,
                                                                instruction->instruction.operationCode);
                } else {
                    TZrUInt32 targetInstructionIndex =
                            (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)operandA2 + 1);
                    backend_aot_write_c_direct_jump(file,
                                                    entry->flatIndex,
                                                    targetInstructionIndex,
                                                    backend_aot_target_is_back_edge(instructionIndex,
                                                                                    targetInstructionIndex));
                }
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF):
                if ((TZrInt64)instructionIndex + (TZrInt64)operandA2 + 1 < 0 ||
                    (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)operandA2 + 1) >=
                            entry->function->instructionsLength) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_instruction(file,
                                                                entry->flatIndex,
                                                                instructionIndex,
                                                                instruction->instruction.operationCode);
                } else {
                    TZrUInt32 targetInstructionIndex =
                            (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)operandA2 + 1);
                    backend_aot_write_c_direct_jump_if(file,
                                                       functionIr,
                                                       entry->flatIndex,
                                                       destinationSlot,
                                                       instructionIndex,
                                                       targetInstructionIndex,
                                                       backend_aot_target_is_back_edge(instructionIndex,
                                                                                       targetInstructionIndex));
                }
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_NULL):
                if ((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1 < 0 ||
                    (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1) >=
                            entry->function->instructionsLength) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_instruction(file,
                                                                entry->flatIndex,
                                                                instructionIndex,
                                                                instruction->instruction.operationCode);
                } else {
                    TZrUInt32 targetInstructionIndex =
                            (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1);
                    backend_aot_write_c_direct_jump_if_null(
                            file,
                            entry->flatIndex,
                            destinationSlot,
                            targetInstructionIndex,
                            backend_aot_target_is_back_edge(instructionIndex, targetInstructionIndex));
                }
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):
                if ((TZrInt64)instructionIndex + (TZrInt64)operandA2 + 1 < 0 ||
                    (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)operandA2 + 1) >=
                            entry->function->instructionsLength) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_instruction(file,
                                                                entry->flatIndex,
                                                                instructionIndex,
                                                                instruction->instruction.operationCode);
                } else {
                    TZrUInt32 targetInstructionIndex =
                            (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)operandA2 + 1);
                    backend_aot_write_c_direct_jump_if_bool_false(
                            file,
                            functionIr,
                            entry->flatIndex,
                            destinationSlot,
                            instructionIndex,
                            targetInstructionIndex,
                            backend_aot_target_is_back_edge(instructionIndex, targetInstructionIndex));
                }
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
                if ((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1 < 0 ||
                    (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1) >=
                            entry->function->instructionsLength) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_instruction(file,
                                                                entry->flatIndex,
                                                                instructionIndex,
                                                                instruction->instruction.operationCode);
                } else {
                    TZrUInt32 targetInstructionIndex =
                            (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1);
                    backend_aot_write_c_direct_jump_if_greater_signed(
                            file,
                            functionIr,
                            entry->flatIndex,
                            destinationSlot,
                            operandA1,
                            instructionIndex,
                            targetInstructionIndex,
                            backend_aot_target_is_back_edge(instructionIndex, targetInstructionIndex));
                }
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
                if ((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1 < 0 ||
                    (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1) >=
                            entry->function->instructionsLength) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_instruction(file,
                                                                entry->flatIndex,
                                                                instructionIndex,
                                                                instruction->instruction.operationCode);
                } else {
                    TZrUInt32 targetInstructionIndex =
                            (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1);
                    backend_aot_write_c_direct_jump_if_less_equal_signed(
                            file,
                            functionIr,
                            entry->flatIndex,
                            destinationSlot,
                            operandA1,
                            instructionIndex,
                            targetInstructionIndex,
                            backend_aot_target_is_back_edge(instructionIndex, targetInstructionIndex));
                }
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
                if ((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1 < 0 ||
                    (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1) >=
                            entry->function->instructionsLength) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_instruction(file,
                                                                entry->flatIndex,
                                                                instructionIndex,
                                                                instruction->instruction.operationCode);
                } else {
                    TZrUInt32 targetInstructionIndex =
                            (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1);
                    backend_aot_write_c_direct_jump_if_not_equal_signed(
                            file,
                            functionIr,
                            entry->flatIndex,
                            destinationSlot,
                            operandA1,
                            instructionIndex,
                            targetInstructionIndex,
                            backend_aot_target_is_back_edge(instructionIndex, targetInstructionIndex));
                }
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
                if ((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1 < 0 ||
                    (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1) >=
                            entry->function->instructionsLength) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_instruction(file,
                                                                entry->flatIndex,
                                                                instructionIndex,
                                                                instruction->instruction.operationCode);
                } else {
                    TZrUInt32 targetInstructionIndex =
                            (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1);
                    backend_aot_write_c_direct_jump_if_not_equal_signed_const(
                            file,
                            functionIr,
                            entry->function,
                            entry->flatIndex,
                            destinationSlot,
                            operandA1,
                            instructionIndex,
                            targetInstructionIndex,
                            backend_aot_target_is_back_edge(instructionIndex, targetInstructionIndex));
                }
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
                if ((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1 < 0 ||
                    (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1) >=
                            entry->function->instructionsLength) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_instruction(file,
                                                                entry->flatIndex,
                                                                instructionIndex,
                                                                instruction->instruction.operationCode);
                } else {
                    TZrUInt32 targetInstructionIndex =
                            (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1);
                    backend_aot_write_c_direct_jump_if_greater_equal_signed_const(
                            file,
                            functionIr,
                            entry->function,
                            entry->flatIndex,
                            destinationSlot,
                            operandA1,
                            instructionIndex,
                            targetInstructionIndex,
                            backend_aot_target_is_back_edge(instructionIndex, targetInstructionIndex));
                }
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
                if ((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1 < 0 ||
                    (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1) >=
                            entry->function->instructionsLength) {
                    backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                    backend_aot_write_c_unsupported_instruction(file,
                                                                entry->flatIndex,
                                                                instructionIndex,
                                                                instruction->instruction.operationCode);
                } else {
                    TZrUInt32 targetInstructionIndex =
                            (TZrUInt32)((TZrInt64)instructionIndex + (TZrInt64)(TZrInt16)operandB1 + 1);
                    backend_aot_write_c_direct_jump_if_greater_signed_const(
                            file,
                            functionIr,
                            entry->function,
                            entry->flatIndex,
                            destinationSlot,
                            operandA1,
                            instructionIndex,
                            targetInstructionIndex,
                            backend_aot_target_is_back_edge(instructionIndex, targetInstructionIndex));
                }
                break;
            case ZR_INSTRUCTION_ENUM(FUNCTION_CALL_SPREAD):
                {
                    const SZrFunctionCallSiteCacheEntry *optional =
                            ZrCore_Function_FindOptionalReceiverCallSite(entry->function, instructionIndex);
                    if (optional != ZR_NULL) {
                        backend_aot_write_c_dynamic_function_call(file, functionIr, destinationSlot,
                                operandA1, optional->argumentCount, ZR_RUNTIME_SEMIR_DEOPT_ID_NONE,
                                (TZrUInt32)(optional - entry->function->callSiteCaches));
                    } else {
                        backend_aot_write_c_spread_function_call(
                                file,
                                functionIr,
                                destinationSlot,
                                operandA1,
                                operandB1);
                    }
                }
                backend_aot_write_c_gc_safepoint(
                        file, "    ", "zr_aot_gc_safepoint_spread_call");
                backend_aot_set_callable_slot_function_index(
                        callableSlotFunctionIndices,
                        entry->function,
                        destinationSlot,
                        ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(FUNCTION_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_CALL):
            case ZR_INSTRUCTION_ENUM(FUNCTION_TAIL_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_TAIL_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_TAIL_CALL):
            case ZR_INSTRUCTION_ENUM(DYN_CALL):
            case ZR_INSTRUCTION_ENUM(DYN_TAIL_CALL):
            {
                const SZrAotExecIrInstruction *execIrInstruction =
                        backend_aot_find_exec_ir_instruction(module, functionIr, instructionIndex);
                TZrBool semirDynamicCall = backend_aot_exec_ir_instruction_is_dynamic_call(execIrInstruction);
                TZrUInt32 deoptId = execIrInstruction != ZR_NULL ? execIrInstruction->deoptId : ZR_RUNTIME_SEMIR_DEOPT_ID_NONE;
                TZrUInt32 calleeFunctionIndex = backend_aot_get_callable_slot_function_index(callableSlotFunctionIndices,
                                                                                              entry->function,
                                                                                              operandA1);
                if (calleeFunctionIndex == ZR_AOT_INVALID_FUNCTION_INDEX) {
                    calleeFunctionIndex =
                            backend_aot_resolve_callable_slot_function_index_before_instruction(functionTable,
                                                                                                state,
                                                                                                entry->function,
                                                                                                instructionIndex,
                                                                                                operandA1,
                                                                                                0);
                }
                if (backend_aot_try_write_c_value_semir_for_exec_instruction(file,
                                                                             state,
                                                                             module,
                                                                             functionIr,
                                                                              instructionIndex,
                                                                              calleeFunctionIndex,
                                                                              requireFullAot,
                                                                              ZR_FALSE)) {
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                    break;
                }
                EZrAotTypedCallResult typedResult = ZR_AOT_TYPED_CALL_NONE;
                if (calleeFunctionIndex != ZR_AOT_INVALID_FUNCTION_INDEX) {
                    /* A handler in another generated module is visible only at runtime.
                     * With a live handler, use the boxed, resumable native entry. */
                    if (operandB1 != 0u) fprintf(file, "    if (state->exceptionHandlerStackLength == 0u) {\n");
                    typedResult = backend_aot_try_write_c_static_direct_typed_function_call(file,
                            functionTable, functionIr, destinationSlot,
                            operandA1, operandB1, instructionIndex,
                            calleeFunctionIndex, requireFullAot);
                    if (operandB1 != 0u) fprintf(file, "    }\n");
                    if (typedResult != ZR_AOT_TYPED_CALL_NONE && operandB1 != 0u) fprintf(file, "    else {\n");
                    if (typedResult == ZR_AOT_TYPED_CALL_NONE || operandB1 != 0u) {
                        backend_aot_write_c_static_direct_function_call(file,
                                                                        functionIr,
                                                                        destinationSlot,
                                                                        operandA1,
                                                                        operandB1,
                                                                        instructionIndex,
                                                                        calleeFunctionIndex);
                    }
                    if (typedResult != ZR_AOT_TYPED_CALL_NONE && operandB1 != 0u) fprintf(file, "    }\n");
                } else if (semirDynamicCall ||
                           instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(DYN_CALL) ||
                           instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(DYN_TAIL_CALL)) {
                    backend_aot_write_c_dynamic_function_call(file, functionIr, destinationSlot, operandA1, operandB1, deoptId, ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE);
                } else {
                    backend_aot_write_c_direct_function_call(file, functionIr, destinationSlot, operandA1, operandB1);
                }
                backend_aot_write_c_gc_safepoint(file, "    ", "zr_aot_gc_safepoint_call");
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(FUNCTION_TAIL_CALL) ||
                    instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(KNOWN_VM_TAIL_CALL) ||
                    instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_TAIL_CALL) ||
                    instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(DYN_TAIL_CALL)) {
                    backend_aot_write_c_call_tail_return(file, typedResult, destinationSlot, publishExports);
                }
                break;
            }
            case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL):
                backend_aot_write_c_known_native_member_call(file,
                                                             functionIr,
                                                             destinationSlot,
                                                             operandA1,
                                                             operandB1);
                backend_aot_write_c_gc_safepoint(file, "    ", "zr_aot_gc_safepoint_known_native_member_call");
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL):
            {
                TZrUInt32 argumentCount = backend_aot_get_callsite_cache_argument_count(
                        entry->function,
                        operandA1,
                        ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET);
                backend_aot_write_c_known_vm_member_call(file,
                                                          functionIr,
                                                          destinationSlot,
                                                          operandA1,
                                                          argumentCount);
                backend_aot_write_c_gc_safepoint(file, "    ", "zr_aot_gc_safepoint_known_vm_member_call");
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            }
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8):
            {
                TZrUInt32 cacheIndex = instruction->instruction.operand.operand0[0];
                TZrUInt32 receiverSourceSlot = instruction->instruction.operand.operand0[1];
                TZrUInt32 argumentSourceSlot = instruction->instruction.operand.operand0[2];
                TZrUInt32 argumentCount = backend_aot_get_callsite_cache_argument_count(
                        entry->function,
                        cacheIndex,
                        ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET);
                backend_aot_write_c_direct_stack_copy(
                        file, functionIr, destinationSlot + 1u, receiverSourceSlot, instructionIndex, ZR_FALSE, ZR_FALSE);
                backend_aot_write_c_direct_stack_copy(
                        file, functionIr, destinationSlot + 2u, argumentSourceSlot, instructionIndex, ZR_FALSE, ZR_FALSE);
                backend_aot_write_c_known_vm_member_call(file,
                                                          functionIr,
                                                          destinationSlot,
                                                          cacheIndex,
                                                          argumentCount);
                backend_aot_write_c_gc_safepoint(file, "    ", "zr_aot_gc_safepoint_known_vm_member_call_load1_u8");
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            }
            case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_TAIL_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS):
            {
                const SZrAotExecIrInstruction *execIrInstruction =
                        backend_aot_find_exec_ir_instruction(module, functionIr, instructionIndex);
                TZrBool semirDynamicCall = backend_aot_exec_ir_instruction_is_dynamic_call(execIrInstruction);
                TZrUInt32 deoptId = execIrInstruction != ZR_NULL ? execIrInstruction->deoptId : ZR_RUNTIME_SEMIR_DEOPT_ID_NONE;
                TZrUInt32 calleeFunctionIndex = backend_aot_get_callable_slot_function_index(callableSlotFunctionIndices,
                                                                                              entry->function,
                                                                                              operandA1);
                if (calleeFunctionIndex == ZR_AOT_INVALID_FUNCTION_INDEX) {
                    calleeFunctionIndex =
                            backend_aot_resolve_callable_slot_function_index_before_instruction(functionTable,
                                                                                                state,
                                                                                                entry->function,
                                                                                                instructionIndex,
                                                                                                operandA1,
                                                                                                0);
                }
                if (backend_aot_try_write_c_value_semir_for_exec_instruction(file,
                                                                             state,
                                                                             module,
                                                                             functionIr,
                                                                              instructionIndex,
                                                                              calleeFunctionIndex,
                                                                              requireFullAot,
                                                                              ZR_FALSE)) {
                    backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                                 entry->function,
                                                                 destinationSlot,
                                                                 ZR_AOT_INVALID_FUNCTION_INDEX);
                    break;
                }
                EZrAotTypedCallResult typedResult = ZR_AOT_TYPED_CALL_NONE;
                if (calleeFunctionIndex != ZR_AOT_INVALID_FUNCTION_INDEX) {
                    typedResult = backend_aot_try_write_c_static_direct_typed_no_arg_function_call(file,
                            functionTable, functionIr, destinationSlot,
                            operandA1, instructionIndex, calleeFunctionIndex, requireFullAot);
                    if (typedResult == ZR_AOT_TYPED_CALL_NONE) {
                        backend_aot_write_c_static_direct_function_call(file,
                                                                        functionIr,
                                                                        destinationSlot,
                                                                        operandA1,
                                                                        0,
                                                                        instructionIndex,
                                                                        calleeFunctionIndex);
                    }
                } else if (semirDynamicCall) {
                    backend_aot_write_c_dynamic_function_call(file, functionIr, destinationSlot, operandA1, 0, deoptId, ZR_RUNTIME_CALLSITE_CACHE_MEMBER_ENTRY_NONE);
                } else {
                    backend_aot_write_c_direct_function_call(file, functionIr, destinationSlot, operandA1, 0);
                }
                backend_aot_write_c_gc_safepoint(file, "    ", "zr_aot_gc_safepoint_call");
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_TAIL_CALL_NO_ARGS) ||
                    instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS) ||
                    instruction->instruction.operationCode ==
                            ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS)) {
                    backend_aot_write_c_call_tail_return(file, typedResult, destinationSlot, publishExports);
                }
                break;
            }
            case ZR_INSTRUCTION_ENUM(TO_INT):
                backend_aot_write_c_direct_to_int(file, functionIr, destinationSlot, operandA1);
                backend_aot_set_callable_slot_function_index(callableSlotFunctionIndices,
                                                             entry->function,
                                                             destinationSlot,
                                                             ZR_AOT_INVALID_FUNCTION_INDEX);
                break;
            case ZR_INSTRUCTION_ENUM(MARK_TO_BE_CLOSED):
                backend_aot_write_c_direct_mark_to_be_closed(file, destinationSlot);
                break;
            case ZR_INSTRUCTION_ENUM(MARK_CLOSE_PROXY):
                backend_aot_write_c_direct_mark_close_proxy(file, destinationSlot, operandA1);
                break;
            case ZR_INSTRUCTION_ENUM(CLOSE_SCOPE):
                backend_aot_write_c_direct_close_scope(file, destinationSlot);
                break;
            case ZR_INSTRUCTION_ENUM(FUNCTION_RETURN):
                if (backend_aot_try_write_c_typed_return(file,
                                                         functionIr,
                                                         operandA1,
                                                         instructionIndex,
                                                         publishExports)) {
                    break;
                }
                if (backend_aot_try_write_c_value_semir_for_exec_instruction(
                            file,
                            state,
                            module,
                            functionIr,
                            instructionIndex,
                            ZR_AOT_INVALID_FUNCTION_INDEX,
                            requireFullAot,
                            (TZrBool)(!publishExports && entry->function->exceptionHandlerCount == 0))) {
                    break;
                }
                if (publishExports) {
                    backend_aot_write_c_publish_exports(file);
                }
                backend_aot_write_c_direct_return(file, operandA1);
                break;
            default:
                backend_aot_note_unsupported(report, entry, instructionIndex, instruction->instruction.operationCode);
                backend_aot_write_c_unsupported_instruction(file,
                                                            entry->flatIndex,
                                                            instructionIndex,
                                                            instruction->instruction.operationCode);
                break;
        }
        /* The fused direct emitters materialize only the frame result. Keep
         * the scalar write promised by the reaching-definition analysis. */
        switch (instruction->instruction.operationCode) {
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST):
            case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST):
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST):
            case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST):
            case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST):
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST):
            case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST):
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST):
            case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST):
            case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST):
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK):
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK):
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST):
                if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot)) {
                    fprintf(file, "    ZR_AOT_C_GUARD(ZrLibrary_AotRuntime_SyncSignedIntLocal(state, &frame, %u, &zr_aot_s%u));\n",
                            (unsigned)destinationSlot, (unsigned)destinationSlot);
                }
                break;
            default:
                break;
        }
    }

    /* 意外落到字节码末尾仍报错；正常 return/fail 经统一出口逆序弹根并析构。 */
    backend_aot_write_c_unsupported_instruction(file, entry->flatIndex, entry->function->instructionsLength, 0);
    fprintf(file, "zr_aot_function_exit:\n");
    if (needsFrameCleanup) {
        fprintf(file, "    if (zr_aot_frame_started) {\n");
        backend_aot_write_c_frame_cleanup(file, state, functionIr);
        fprintf(file, "    }\n");
    }
    if (needsReferenceLocalRootFrame) {
        backend_aot_write_c_reference_local_root_frame_cleanup(file);
    }
    if (needsGcRootFrame) {
        backend_aot_write_c_frame_root_cleanup(file);
    }
    fprintf(file, "    return zr_aot_return_value;\n");
    fprintf(file, "}\n#undef ZR_AOT_ARITH_FAULT\n");
    if (entry->function->exceptionHandlerCount > 0) {
        fprintf(file, "#undef ZR_AOT_ARITH_RESUME\n#define ZR_AOT_ARITH_RESUME() ((void)0)\n");
    }
    backend_aot_release_callable_slot_function_indices(state, entry->function, callableSlotFunctionIndices);
}
