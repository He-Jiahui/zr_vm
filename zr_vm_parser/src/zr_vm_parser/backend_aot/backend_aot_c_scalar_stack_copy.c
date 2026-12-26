#include "backend_aot/backend_aot_c_scalar_stack_copy.h"
#include "backend_aot/backend_aot_c_scalar_locals.h"

static EZrStaticCType backend_aot_c_scalar_stack_copy_normalize_static_type(EZrStaticCType staticCType) {
    switch (staticCType) {
        case ZR_STATIC_C_TYPE_BOOL:
            return ZR_STATIC_C_TYPE_BOOL;
        case ZR_STATIC_C_TYPE_I8:
        case ZR_STATIC_C_TYPE_I16:
        case ZR_STATIC_C_TYPE_I32:
        case ZR_STATIC_C_TYPE_I64:
            return ZR_STATIC_C_TYPE_I64;
        case ZR_STATIC_C_TYPE_U8:
        case ZR_STATIC_C_TYPE_U16:
        case ZR_STATIC_C_TYPE_U32:
        case ZR_STATIC_C_TYPE_U64:
            return ZR_STATIC_C_TYPE_U64;
        case ZR_STATIC_C_TYPE_F32:
        case ZR_STATIC_C_TYPE_F64:
            return ZR_STATIC_C_TYPE_F64;
        default:
            return ZR_STATIC_C_TYPE_DYNAMIC;
    }
}

static EZrStaticCType backend_aot_c_scalar_stack_copy_static_type_from_type_ref(
        const SZrFunctionTypedTypeRef *typeRef) {
    EZrStaticCType normalizedType;

    if (typeRef == ZR_NULL) {
        return ZR_STATIC_C_TYPE_DYNAMIC;
    }

    normalizedType = backend_aot_c_scalar_stack_copy_normalize_static_type(typeRef->staticCType);
    if (normalizedType != ZR_STATIC_C_TYPE_DYNAMIC) {
        return normalizedType;
    }

    switch (typeRef->baseType) {
        case ZR_VALUE_TYPE_BOOL:
            return ZR_STATIC_C_TYPE_BOOL;
        case ZR_VALUE_TYPE_INT8:
        case ZR_VALUE_TYPE_INT16:
        case ZR_VALUE_TYPE_INT32:
        case ZR_VALUE_TYPE_INT64:
            return ZR_STATIC_C_TYPE_I64;
        case ZR_VALUE_TYPE_UINT8:
        case ZR_VALUE_TYPE_UINT16:
        case ZR_VALUE_TYPE_UINT32:
        case ZR_VALUE_TYPE_UINT64:
            return ZR_STATIC_C_TYPE_U64;
        case ZR_VALUE_TYPE_FLOAT:
        case ZR_VALUE_TYPE_DOUBLE:
            return ZR_STATIC_C_TYPE_F64;
        default:
            return ZR_STATIC_C_TYPE_DYNAMIC;
    }
}

TZrBool backend_aot_c_scalar_stack_copy_binding_holds_reference(const SZrFunctionTypedLocalBinding *binding) {
    return (TZrBool)((binding->roleFlags & ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_MASK &
                      ~(TZrUInt32)ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_VALUE) != 0u);
}

EZrStaticCType backend_aot_c_scalar_stack_copy_parameter_static_type(const SZrFunction *function, TZrUInt32 slot) {
    for (TZrUInt32 index = 0u; index < function->typedLocalBindingLength; index++) {
        const SZrFunctionTypedLocalBinding *binding = &function->typedLocalBindings[index];

        if (binding->stackSlot == slot &&
            (binding->roleFlags & ZR_FUNCTION_TYPED_LOCAL_ROLE_PARAMETER_PASSING_MASK) != 0u) {
            return backend_aot_c_scalar_stack_copy_binding_holds_reference(binding)
                           ? ZR_STATIC_C_TYPE_DYNAMIC
                           : backend_aot_c_scalar_stack_copy_static_type_from_type_ref(&binding->type);
        }
    }
    return ZR_STATIC_C_TYPE_DYNAMIC;
}

static EZrStaticCType backend_aot_c_scalar_stack_copy_static_type_for_slot(const SZrFunction *function,
                                                                           TZrUInt32 slot) {
    TZrUInt32 bindingIndex;

    if (function == ZR_NULL || function->typedLocalBindings == ZR_NULL) {
        return ZR_STATIC_C_TYPE_DYNAMIC;
    }

    for (bindingIndex = 0u; bindingIndex < function->typedLocalBindingLength; bindingIndex++) {
        const SZrFunctionTypedLocalBinding *binding = &function->typedLocalBindings[bindingIndex];
        EZrStaticCType staticCType;

        if (binding->stackSlot != slot || backend_aot_c_scalar_stack_copy_binding_holds_reference(binding)) {
            continue;
        }

        staticCType = backend_aot_c_scalar_stack_copy_static_type_from_type_ref(&binding->type);
        if (staticCType != ZR_STATIC_C_TYPE_DYNAMIC) {
            return staticCType;
        }
    }

    return ZR_STATIC_C_TYPE_DYNAMIC;
}

static TZrBool backend_aot_c_scalar_stack_copy_instruction_writes_ownership(
        EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(OWN_UNIQUE):
        case ZR_INSTRUCTION_ENUM(OWN_BORROW):
        case ZR_INSTRUCTION_ENUM(OWN_LOAN):
        case ZR_INSTRUCTION_ENUM(OWN_RETURN_LOAN):
        case ZR_INSTRUCTION_ENUM(OWN_SHARE):
        case ZR_INSTRUCTION_ENUM(OWN_DEGRADE):
        case ZR_INSTRUCTION_ENUM(OWN_DETACH):
        case ZR_INSTRUCTION_ENUM(OWN_VIEW_SHARED):
        case ZR_INSTRUCTION_ENUM(OWN_VIEW_MUT):
        case ZR_INSTRUCTION_ENUM(OWN_INTO_GC_BOX):
        case ZR_INSTRUCTION_ENUM(OWN_RETURN_TO_GC):
        case ZR_INSTRUCTION_ENUM(OWN_WAKE):
        case ZR_INSTRUCTION_ENUM(OWN_DROP):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

TZrBool backend_aot_c_scalar_stack_copy_has_scalar_provenance_before(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 slot,
        TZrUInt32 execInstructionIndex) {
    const SZrFunction *function;
    TZrUInt32 blockStart = 0u;
    TZrBool foundBlock = ZR_FALSE;

    if (functionIr == ZR_NULL || functionIr->function == ZR_NULL ||
        functionIr->function->instructionsList == ZR_NULL) {
        return ZR_FALSE;
    }

    function = functionIr->function;
    for (TZrUInt32 blockIndex = 0u; blockIndex < functionIr->basicBlockCount; blockIndex++) {
        const SZrAotExecIrBasicBlock *block = &functionIr->basicBlocks[blockIndex];
        TZrUInt32 blockEnd = block->firstExecInstructionIndex + block->instructionCount;

        if (execInstructionIndex >= block->firstExecInstructionIndex &&
            execInstructionIndex <= blockEnd) {
            blockStart = block->firstExecInstructionIndex;
            foundBlock = ZR_TRUE;
            break;
        }
    }
    if (!foundBlock || execInstructionIndex > function->instructionsLength) {
        return ZR_FALSE;
    }

    for (TZrUInt32 scanIndex = execInstructionIndex; scanIndex > blockStart; scanIndex--) {
        const TZrInstruction *instruction = &function->instructionsList[scanIndex - 1u];
        EZrInstructionCode opcode =
                (EZrInstructionCode)instruction->instruction.operationCode;

        if (opcode == ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2) &&
            instruction->instruction.operand.operand1[0] == slot) {
            return ZR_FALSE;
        }
        if (instruction->instruction.operandExtra != slot) {
            continue;
        }
        if (opcode == ZR_INSTRUCTION_OP_GET_STACK ||
            opcode == ZR_INSTRUCTION_OP_SET_STACK) {
            TZrInt32 copiedSourceSlot = instruction->instruction.operand.operand2[0];

            if (copiedSourceSlot < 0 || (TZrUInt32)copiedSourceSlot == slot) {
                return ZR_FALSE;
            }
            if (backend_aot_c_scalar_stack_copy_static_type_for_slot(
                        function, (TZrUInt32)copiedSourceSlot) !=
                ZR_STATIC_C_TYPE_DYNAMIC) {
                return ZR_TRUE;
            }
            return backend_aot_c_scalar_stack_copy_has_scalar_provenance_before(
                    functionIr, (TZrUInt32)copiedSourceSlot, scanIndex - 1u);
        }

        if (backend_aot_c_scalar_stack_copy_instruction_writes_ownership(opcode)) {
            return ZR_FALSE;
        }

        return backend_aot_c_scalar_locals_instruction_writes_primitive(
                functionIr, scanIndex - 1u, slot);
    }

    return (TZrBool)(
            (backend_aot_c_scalar_locals_has_bool_slot(functionIr, slot) &&
             backend_aot_c_scalar_locals_bool_written_before(
                     functionIr, slot, execInstructionIndex)) ||
            (backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot) &&
             backend_aot_c_scalar_locals_i64_written_before(
                     functionIr, slot, execInstructionIndex)) ||
            (backend_aot_c_scalar_locals_has_u64_slot(functionIr, slot) &&
             backend_aot_c_scalar_locals_u64_written_before(
                     functionIr, slot, execInstructionIndex)) ||
            (backend_aot_c_scalar_locals_has_f64_slot(functionIr, slot) &&
             backend_aot_c_scalar_locals_f64_written_before(
                     functionIr, slot, execInstructionIndex)));
}

TZrUInt32 backend_aot_c_scalar_stack_copy_source_reaching_runtime_scalar_kind_mask_before(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 sourceSlot,
        TZrUInt32 execInstructionIndex) {
    TZrUInt32 kindMask = ZR_AOT_RUNTIME_SCALAR_KIND_NONE;

    if (functionIr == ZR_NULL || functionIr->function == ZR_NULL) {
        return kindMask;
    }

    if (backend_aot_c_scalar_locals_has_bool_slot(functionIr, sourceSlot) &&
        backend_aot_c_scalar_locals_bool_written_before(
                functionIr, sourceSlot, execInstructionIndex)) {
        kindMask |= ZR_AOT_RUNTIME_SCALAR_KIND_BOOL;
    }
    if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, sourceSlot) &&
        backend_aot_c_scalar_locals_i64_written_before(
                functionIr, sourceSlot, execInstructionIndex)) {
        kindMask |= ZR_AOT_RUNTIME_SCALAR_KIND_I64;
    }
    if (backend_aot_c_scalar_locals_has_u64_slot(functionIr, sourceSlot) &&
        backend_aot_c_scalar_locals_u64_written_before(
                functionIr, sourceSlot, execInstructionIndex)) {
        kindMask |= ZR_AOT_RUNTIME_SCALAR_KIND_U64;
    }
    if (backend_aot_c_scalar_locals_has_f64_slot(functionIr, sourceSlot) &&
        backend_aot_c_scalar_locals_f64_written_before(
                functionIr, sourceSlot, execInstructionIndex)) {
        kindMask |= ZR_AOT_RUNTIME_SCALAR_KIND_F64;
    }

    return kindMask;
}

TZrBool backend_aot_c_scalar_stack_copy_destination_is_next_ownership_source(
        const SZrFunction *function,
        TZrUInt32 instructionIndex,
        TZrUInt32 destinationSlot) {
    const TZrInstruction *nextInstruction;

    if (function == ZR_NULL || function->instructionsList == ZR_NULL ||
        instructionIndex + 1u >= function->instructionsLength) {
        return ZR_FALSE;
    }

    nextInstruction = &function->instructionsList[instructionIndex + 1u];
    if (!backend_aot_c_scalar_stack_copy_instruction_writes_ownership(
                (EZrInstructionCode)nextInstruction->instruction.operationCode)) {
        return ZR_FALSE;
    }

    return (TZrBool)(nextInstruction->instruction.operand.operand1[0] == destinationSlot);
}

static TZrBool backend_aot_c_scalar_stack_copy_instruction_is_call_result_write(
        EZrInstructionCode opcode);

static TZrBool backend_aot_c_scalar_stack_copy_source_has_dynamic_stack_copy_write(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 sourceSlot,
        TZrUInt32 execInstructionIndex) {
    const SZrFunction *function;
    TZrUInt32 blockIndex;
    TZrUInt32 blockStart = 0u;
    TZrBool foundBlock = ZR_FALSE;
    TZrUInt32 scanIndex;

    if (functionIr == ZR_NULL ||
        functionIr->function == ZR_NULL ||
        functionIr->function->instructionsList == ZR_NULL) {
        return ZR_FALSE;
    }

    function = functionIr->function;
    for (blockIndex = 0u; blockIndex < functionIr->basicBlockCount; blockIndex++) {
        const SZrAotExecIrBasicBlock *block = &functionIr->basicBlocks[blockIndex];
        TZrUInt32 blockEnd = block->firstExecInstructionIndex + block->instructionCount;

        if (execInstructionIndex >= block->firstExecInstructionIndex &&
            execInstructionIndex < blockEnd) {
            blockStart = block->firstExecInstructionIndex;
            foundBlock = ZR_TRUE;
            break;
        }
    }
    if (!foundBlock || execInstructionIndex > function->instructionsLength) {
        return ZR_FALSE;
    }

    for (scanIndex = execInstructionIndex; scanIndex > blockStart; scanIndex--) {
        const TZrInstruction *instruction = &function->instructionsList[scanIndex - 1u];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrInt32 copiedSourceSlot;

        if (instruction->instruction.operandExtra == sourceSlot &&
            backend_aot_c_scalar_stack_copy_instruction_is_call_result_write(opcode)) {
            return ZR_FALSE;
        }

        if ((opcode != ZR_INSTRUCTION_OP_GET_STACK && opcode != ZR_INSTRUCTION_OP_SET_STACK) ||
            instruction->instruction.operandExtra != sourceSlot) {
            continue;
        }

        copiedSourceSlot = instruction->instruction.operand.operand2[0];
        if (copiedSourceSlot >= 0 &&
            (TZrUInt32)copiedSourceSlot != sourceSlot &&
            backend_aot_c_scalar_stack_copy_static_type_for_slot(
                    function, (TZrUInt32)copiedSourceSlot) == ZR_STATIC_C_TYPE_DYNAMIC &&
            !backend_aot_c_scalar_stack_copy_has_scalar_provenance_before(
                    functionIr, (TZrUInt32)copiedSourceSlot, scanIndex - 1u)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static EZrStaticCType backend_aot_c_scalar_stack_copy_static_type_from_locals(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 slot) {
    if (backend_aot_c_scalar_locals_has_bool_slot(functionIr, slot)) {
        return ZR_STATIC_C_TYPE_BOOL;
    }
    if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot)) {
        return ZR_STATIC_C_TYPE_I64;
    }
    if (backend_aot_c_scalar_locals_has_u64_slot(functionIr, slot)) {
        return ZR_STATIC_C_TYPE_U64;
    }
    if (backend_aot_c_scalar_locals_has_f64_slot(functionIr, slot)) {
        return ZR_STATIC_C_TYPE_F64;
    }

    return ZR_STATIC_C_TYPE_DYNAMIC;
}

static void backend_aot_c_scalar_stack_copy_write_release_destination(FILE *file) {
    fprintf(file,
            "        if (zr_aot_destination->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||\n"
            "            zr_aot_destination->isGarbageCollectable) {\n"
            "            ZrCore_Ownership_ReleaseValue(state, zr_aot_destination);\n"
            "        }\n");
}

static void backend_aot_c_scalar_stack_copy_write_plain_tail(FILE *file) {
    fprintf(file,
            "        zr_aot_destination->isGarbageCollectable = ZR_FALSE;\n"
            "        zr_aot_destination->isNative = ZR_TRUE;\n"
            "        zr_aot_destination->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;\n"
            "        zr_aot_destination->ownershipControl = ZR_NULL;\n"
            "        zr_aot_destination->ownershipWeakRef = ZR_NULL;\n"
            "    }\n");
}

static TZrBool backend_aot_c_scalar_stack_copy_source_local_written_before(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 sourceSlot,
        TZrUInt32 execInstructionIndex,
        EZrStaticCType staticCType) {
    switch (staticCType) {
        case ZR_STATIC_C_TYPE_BOOL:
            return backend_aot_c_scalar_locals_bool_written_before(functionIr, sourceSlot, execInstructionIndex);
        case ZR_STATIC_C_TYPE_I64:
            return backend_aot_c_scalar_locals_i64_written_before(functionIr, sourceSlot, execInstructionIndex);
        case ZR_STATIC_C_TYPE_U64:
            return backend_aot_c_scalar_locals_u64_written_before(functionIr, sourceSlot, execInstructionIndex);
        case ZR_STATIC_C_TYPE_F64:
            return backend_aot_c_scalar_locals_f64_written_before(functionIr, sourceSlot, execInstructionIndex);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_stack_copy_source_slot_is_parameter(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 sourceSlot) {
    if (functionIr == ZR_NULL) {
        return ZR_FALSE;
    }

    return (TZrBool)(sourceSlot < functionIr->frameLayout.parameterCount ||
                     (functionIr->function != ZR_NULL && sourceSlot < functionIr->function->parameterCount));
}

static TZrBool backend_aot_c_scalar_stack_copy_source_local_is_available(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 sourceSlot,
        TZrUInt32 execInstructionIndex,
        EZrStaticCType staticCType) {
    if (backend_aot_c_scalar_stack_copy_source_has_dynamic_stack_copy_write(
                functionIr, sourceSlot, execInstructionIndex)) {
        return ZR_FALSE;
    }
    switch (staticCType) {
        case ZR_STATIC_C_TYPE_BOOL:
            return (TZrBool)(backend_aot_c_scalar_locals_has_bool_slot(functionIr, sourceSlot) &&
                             backend_aot_c_scalar_stack_copy_source_local_written_before(
                                     functionIr, sourceSlot, execInstructionIndex, staticCType));
        case ZR_STATIC_C_TYPE_I64:
            return (TZrBool)(backend_aot_c_scalar_locals_has_i64_slot(functionIr, sourceSlot) &&
                             backend_aot_c_scalar_stack_copy_source_local_written_before(
                                     functionIr, sourceSlot, execInstructionIndex, staticCType));
        case ZR_STATIC_C_TYPE_U64:
            return (TZrBool)(backend_aot_c_scalar_locals_has_u64_slot(functionIr, sourceSlot) &&
                             backend_aot_c_scalar_stack_copy_source_local_written_before(
                                     functionIr, sourceSlot, execInstructionIndex, staticCType));
        case ZR_STATIC_C_TYPE_F64:
            return (TZrBool)(backend_aot_c_scalar_locals_has_f64_slot(functionIr, sourceSlot) &&
                             backend_aot_c_scalar_stack_copy_source_local_written_before(
                                     functionIr, sourceSlot, execInstructionIndex, staticCType));
        default:
            return ZR_FALSE;
    }
}

TZrBool backend_aot_c_scalar_stack_copy_source_can_use_local(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 sourceSlot,
        TZrUInt32 execInstructionIndex,
        EZrStaticCType staticCType) {
    return backend_aot_c_scalar_stack_copy_source_local_is_available(
            functionIr, sourceSlot, execInstructionIndex, staticCType);
}

static TZrBool backend_aot_c_scalar_stack_copy_destination_local_is_available(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 destinationSlot,
        EZrStaticCType staticCType) {
    switch (staticCType) {
        case ZR_STATIC_C_TYPE_BOOL:
            return backend_aot_c_scalar_locals_has_bool_slot(functionIr, destinationSlot);
        case ZR_STATIC_C_TYPE_I64:
            return backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot);
        case ZR_STATIC_C_TYPE_U64:
            return backend_aot_c_scalar_locals_has_u64_slot(functionIr, destinationSlot);
        case ZR_STATIC_C_TYPE_F64:
            return backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_stack_copy_destination_can_remain_local_only(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 destinationSlot,
        TZrUInt32 execInstructionIndex,
        EZrStaticCType staticCType) {
    switch (staticCType) {
        case ZR_STATIC_C_TYPE_BOOL:
            return backend_aot_c_scalar_locals_bool_result_can_skip_value_slot(
                    functionIr, destinationSlot, execInstructionIndex);
        case ZR_STATIC_C_TYPE_I64:
            return backend_aot_c_scalar_locals_i64_result_can_skip_value_slot(
                    functionIr, destinationSlot, execInstructionIndex);
        case ZR_STATIC_C_TYPE_U64:
            return backend_aot_c_scalar_locals_u64_result_can_skip_value_slot(
                    functionIr, destinationSlot, execInstructionIndex);
        case ZR_STATIC_C_TYPE_F64:
            return backend_aot_c_scalar_locals_f64_result_can_skip_value_slot(
                    functionIr, destinationSlot, execInstructionIndex);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_stack_copy_instruction_is_call_result_write(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(FUNCTION_CALL):
        case ZR_INSTRUCTION_ENUM(FUNCTION_CALL_SPREAD):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL_RECV_U8):
        case ZR_INSTRUCTION_ENUM(DYN_CALL):
        case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_CACHED):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_stack_copy_source_is_previous_call_result(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 sourceSlot,
        TZrUInt32 execInstructionIndex) {
    const TZrInstruction *instruction;

    if (functionIr == ZR_NULL ||
        functionIr->function == ZR_NULL ||
        functionIr->function->instructionsList == ZR_NULL ||
        execInstructionIndex == 0u ||
        execInstructionIndex > functionIr->function->instructionsLength) {
        return ZR_FALSE;
    }

    instruction = &functionIr->function->instructionsList[execInstructionIndex - 1u];
    return (TZrBool)(instruction->instruction.operandExtra == sourceSlot &&
                     backend_aot_c_scalar_stack_copy_instruction_is_call_result_write(
                             (EZrInstructionCode)instruction->instruction.operationCode));
}

static TZrBool backend_aot_c_scalar_stack_copy_try_prefer_available_source_type(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 destinationSlot,
        TZrUInt32 sourceSlot,
        TZrUInt32 execInstructionIndex,
        EZrStaticCType candidateType,
        TZrBool forceValueSlotWrite,
        EZrStaticCType *ioStaticCType,
        TZrBool *outHasSourceLocal) {
    TZrBool hasSourceLocal;

    if (ioStaticCType == ZR_NULL ||
        outHasSourceLocal == ZR_NULL) {
        return ZR_FALSE;
    }

    hasSourceLocal = backend_aot_c_scalar_stack_copy_source_local_is_available(
            functionIr, sourceSlot, execInstructionIndex, candidateType);
    if (!hasSourceLocal &&
        !(forceValueSlotWrite &&
          candidateType == ZR_STATIC_C_TYPE_BOOL &&
          backend_aot_c_scalar_locals_has_bool_slot(functionIr, sourceSlot) &&
          backend_aot_c_scalar_stack_copy_source_is_previous_call_result(
                  functionIr, sourceSlot, execInstructionIndex))) {
        return ZR_FALSE;
    }

    if (*ioStaticCType == candidateType) {
        *outHasSourceLocal = ZR_TRUE;
        return ZR_TRUE;
    }

    if (!forceValueSlotWrite &&
        !backend_aot_c_scalar_stack_copy_destination_local_is_available(
                functionIr, destinationSlot, candidateType)) {
        return ZR_FALSE;
    }

    *ioStaticCType = candidateType;
    *outHasSourceLocal = ZR_TRUE;
    return ZR_TRUE;
}

static TZrBool backend_aot_c_scalar_stack_copy_prefer_available_source_type(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 destinationSlot,
        TZrUInt32 sourceSlot,
        TZrUInt32 execInstructionIndex,
        TZrBool forceValueSlotWrite,
        EZrStaticCType *ioStaticCType,
        TZrBool *outHasSourceLocal) {
    /* A signed constant sets both integer locals. Keep a type that already fits, and otherwise try signed first. */
    if (backend_aot_c_scalar_stack_copy_source_local_is_available(
                functionIr, sourceSlot, execInstructionIndex, *ioStaticCType)) {
        *outHasSourceLocal = ZR_TRUE;
        return ZR_TRUE;
    }
    if (backend_aot_c_scalar_stack_copy_try_prefer_available_source_type(functionIr,
                                                                         destinationSlot,
                                                                         sourceSlot,
                                                                         execInstructionIndex,
                                                                         ZR_STATIC_C_TYPE_BOOL,
                                                                         forceValueSlotWrite,
                                                                         ioStaticCType,
                                                                         outHasSourceLocal)) {
        return ZR_TRUE;
    }
    if (backend_aot_c_scalar_stack_copy_try_prefer_available_source_type(functionIr,
                                                                         destinationSlot,
                                                                         sourceSlot,
                                                                         execInstructionIndex,
                                                                         ZR_STATIC_C_TYPE_I64,
                                                                         forceValueSlotWrite,
                                                                         ioStaticCType,
                                                                         outHasSourceLocal)) {
        return ZR_TRUE;
    }
    if (backend_aot_c_scalar_stack_copy_try_prefer_available_source_type(functionIr,
                                                                         destinationSlot,
                                                                         sourceSlot,
                                                                         execInstructionIndex,
                                                                         ZR_STATIC_C_TYPE_U64,
                                                                         forceValueSlotWrite,
                                                                         ioStaticCType,
                                                                         outHasSourceLocal)) {
        return ZR_TRUE;
    }
    return backend_aot_c_scalar_stack_copy_try_prefer_available_source_type(functionIr,
                                                                           destinationSlot,
                                                                           sourceSlot,
                                                                           execInstructionIndex,
                                                                           ZR_STATIC_C_TYPE_F64,
                                                                           forceValueSlotWrite,
                                                                           ioStaticCType,
                                                                           outHasSourceLocal);
}

static void backend_aot_write_c_scalar_stack_copy_i64(FILE *file,
                                                       TZrUInt32 destinationSlot,
                                                       TZrUInt32 sourceSlot,
                                                       TZrBool hasSourceLocal,
                                                       TZrBool hasDestinationLocal,
                                                       TZrBool forceValueSlotWrite) {
    if (!forceValueSlotWrite && hasSourceLocal && hasDestinationLocal) {
        fprintf(file,
                "    {\n"
                "        /* zr_aot_scalar_stack_copy_i64 dstSlot=%u srcSlot=%u */\n"
                "        zr_aot_s%u = zr_aot_s%u;\n"
                "    }\n",
                (unsigned)destinationSlot,
                (unsigned)sourceSlot,
                (unsigned)destinationSlot,
                (unsigned)sourceSlot);
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_scalar_stack_copy_i64 dstSlot=%u srcSlot=%u */\n"
            "        SZrTypeValue *zr_aot_destination = ZR_NULL;\n"
            "        const SZrTypeValue *zr_aot_source = ZR_NULL;\n"
            "        TZrInt64 zr_aot_s_value;\n"
            "        if (frame.slotBase == ZR_NULL || %u >= frame.generatedFrameSlotCount ||\n"
            "            %u >= frame.generatedFrameSlotCount) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_destination = &frame.slotBase[%u].value;\n"
            "        zr_aot_source = &frame.slotBase[%u].value;\n",
            (unsigned)destinationSlot,
            (unsigned)sourceSlot,
            (unsigned)destinationSlot,
            (unsigned)sourceSlot,
            (unsigned)destinationSlot,
            (unsigned)sourceSlot);
    if (!hasSourceLocal) {
        fprintf(file,
                "        if (!ZR_VALUE_IS_TYPE_SIGNED_INT(zr_aot_source->type)) {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n");
    }
    if (hasSourceLocal) {
        fprintf(file, "        zr_aot_s_value = zr_aot_s%u;\n", (unsigned)sourceSlot);
    } else {
        fprintf(file, "        zr_aot_s_value = zr_aot_source->value.nativeObject.nativeInt64;\n");
    }
    backend_aot_c_scalar_stack_copy_write_release_destination(file);
    fprintf(file,
            "        zr_aot_destination->type = ZR_VALUE_TYPE_INT64;\n"
            "        zr_aot_destination->value.nativeObject.nativeInt64 = zr_aot_s_value;\n");
    if (hasDestinationLocal) {
        fprintf(file, "        zr_aot_s%u = zr_aot_s_value;\n", (unsigned)destinationSlot);
    }
    backend_aot_c_scalar_stack_copy_write_plain_tail(file);
}

static void backend_aot_write_c_scalar_stack_copy_u64(FILE *file,
                                                       TZrUInt32 destinationSlot,
                                                       TZrUInt32 sourceSlot,
                                                       TZrBool hasSourceLocal,
                                                       TZrBool hasDestinationLocal,
                                                       TZrBool forceValueSlotWrite) {
    if (!forceValueSlotWrite && hasSourceLocal && hasDestinationLocal) {
        fprintf(file,
                "    {\n"
                "        /* zr_aot_scalar_stack_copy_u64 dstSlot=%u srcSlot=%u */\n"
                "        zr_aot_u%u = zr_aot_u%u;\n"
                "    }\n",
                (unsigned)destinationSlot,
                (unsigned)sourceSlot,
                (unsigned)destinationSlot,
                (unsigned)sourceSlot);
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_scalar_stack_copy_u64 dstSlot=%u srcSlot=%u */\n"
            "        SZrTypeValue *zr_aot_destination = ZR_NULL;\n"
            "        const SZrTypeValue *zr_aot_source = ZR_NULL;\n"
            "        TZrUInt64 zr_aot_u_value;\n"
            "        if (frame.slotBase == ZR_NULL || %u >= frame.generatedFrameSlotCount ||\n"
            "            %u >= frame.generatedFrameSlotCount) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_destination = &frame.slotBase[%u].value;\n"
            "        zr_aot_source = &frame.slotBase[%u].value;\n",
            (unsigned)destinationSlot,
            (unsigned)sourceSlot,
            (unsigned)destinationSlot,
            (unsigned)sourceSlot,
            (unsigned)destinationSlot,
            (unsigned)sourceSlot);
    if (!hasSourceLocal) {
        fprintf(file,
                "        if (!ZR_VALUE_IS_TYPE_UNSIGNED_INT(zr_aot_source->type)) {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n");
    }
    if (hasSourceLocal) {
        fprintf(file, "        zr_aot_u_value = zr_aot_u%u;\n", (unsigned)sourceSlot);
    } else {
        fprintf(file, "        zr_aot_u_value = zr_aot_source->value.nativeObject.nativeUInt64;\n");
    }
    backend_aot_c_scalar_stack_copy_write_release_destination(file);
    fprintf(file,
            "        zr_aot_destination->type = ZR_VALUE_TYPE_UINT64;\n"
            "        zr_aot_destination->value.nativeObject.nativeUInt64 = zr_aot_u_value;\n");
    if (hasDestinationLocal) {
        fprintf(file, "        zr_aot_u%u = zr_aot_u_value;\n", (unsigned)destinationSlot);
    }
    backend_aot_c_scalar_stack_copy_write_plain_tail(file);
}

static void backend_aot_write_c_scalar_stack_copy_f64(FILE *file,
                                                       TZrUInt32 destinationSlot,
                                                       TZrUInt32 sourceSlot,
                                                       TZrBool hasSourceLocal,
                                                       TZrBool hasDestinationLocal,
                                                       TZrBool forceValueSlotWrite) {
    if (!forceValueSlotWrite && hasSourceLocal && hasDestinationLocal) {
        fprintf(file,
                "    {\n"
                "        /* zr_aot_scalar_stack_copy_f64 dstSlot=%u srcSlot=%u */\n"
                "        zr_aot_f%u = zr_aot_f%u;\n"
                "    }\n",
                (unsigned)destinationSlot,
                (unsigned)sourceSlot,
                (unsigned)destinationSlot,
                (unsigned)sourceSlot);
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_scalar_stack_copy_f64 dstSlot=%u srcSlot=%u */\n"
            "        SZrTypeValue *zr_aot_destination = ZR_NULL;\n"
            "        const SZrTypeValue *zr_aot_source = ZR_NULL;\n"
            "        TZrFloat64 zr_aot_f_value;\n"
            "        if (frame.slotBase == ZR_NULL || %u >= frame.generatedFrameSlotCount ||\n"
            "            %u >= frame.generatedFrameSlotCount) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_destination = &frame.slotBase[%u].value;\n"
            "        zr_aot_source = &frame.slotBase[%u].value;\n",
            (unsigned)destinationSlot,
            (unsigned)sourceSlot,
            (unsigned)destinationSlot,
            (unsigned)sourceSlot,
            (unsigned)destinationSlot,
            (unsigned)sourceSlot);
    if (!hasSourceLocal) {
        fprintf(file,
                "        if (!ZR_VALUE_IS_TYPE_FLOAT(zr_aot_source->type)) {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n");
    }
    if (hasSourceLocal) {
        fprintf(file, "        zr_aot_f_value = zr_aot_f%u;\n", (unsigned)sourceSlot);
    } else {
        fprintf(file, "        zr_aot_f_value = zr_aot_source->value.nativeObject.nativeDouble;\n");
    }
    backend_aot_c_scalar_stack_copy_write_release_destination(file);
    fprintf(file,
            "        zr_aot_destination->type = ZR_VALUE_TYPE_DOUBLE;\n"
            "        zr_aot_destination->value.nativeObject.nativeDouble = zr_aot_f_value;\n");
    if (hasDestinationLocal) {
        fprintf(file, "        zr_aot_f%u = zr_aot_f_value;\n", (unsigned)destinationSlot);
    }
    backend_aot_c_scalar_stack_copy_write_plain_tail(file);
}

static void backend_aot_write_c_scalar_stack_copy_bool(FILE *file,
                                                        TZrUInt32 destinationSlot,
                                                        TZrUInt32 sourceSlot,
                                                        TZrBool hasSourceLocal,
                                                        TZrBool hasDestinationLocal,
                                                        TZrBool forceValueSlotWrite) {
    if (!forceValueSlotWrite && hasSourceLocal && hasDestinationLocal) {
        fprintf(file,
                "    {\n"
                "        /* zr_aot_scalar_stack_copy_bool dstSlot=%u srcSlot=%u */\n"
                "        zr_aot_b%u = (TZrBool)(zr_aot_b%u != 0u);\n"
                "    }\n",
                (unsigned)destinationSlot,
                (unsigned)sourceSlot,
                (unsigned)destinationSlot,
                (unsigned)sourceSlot);
        return;
    }

    fprintf(file,
            "    {\n"
            "        /* zr_aot_scalar_stack_copy_bool dstSlot=%u srcSlot=%u */\n"
            "        SZrTypeValue *zr_aot_destination = ZR_NULL;\n"
            "        const SZrTypeValue *zr_aot_source = ZR_NULL;\n"
            "        TZrBool zr_aot_b_value;\n"
            "        if (frame.slotBase == ZR_NULL || %u >= frame.generatedFrameSlotCount ||\n"
            "            %u >= frame.generatedFrameSlotCount) {\n"
            "            ZR_AOT_C_FAIL();\n"
            "        }\n"
            "        zr_aot_destination = &frame.slotBase[%u].value;\n"
            "        zr_aot_source = &frame.slotBase[%u].value;\n",
            (unsigned)destinationSlot,
            (unsigned)sourceSlot,
            (unsigned)destinationSlot,
            (unsigned)sourceSlot,
            (unsigned)destinationSlot,
            (unsigned)sourceSlot);
    if (!hasSourceLocal) {
        fprintf(file,
                "        if (!ZR_VALUE_IS_TYPE_BOOL(zr_aot_source->type)) {\n"
                "            ZR_AOT_C_FAIL();\n"
                "        }\n");
    }
    if (hasSourceLocal) {
        fprintf(file, "        zr_aot_b_value = zr_aot_b%u;\n", (unsigned)sourceSlot);
    } else {
        fprintf(file, "        zr_aot_b_value = zr_aot_source->value.nativeObject.nativeBool;\n");
    }
    backend_aot_c_scalar_stack_copy_write_release_destination(file);
    fprintf(file,
            "        zr_aot_destination->type = ZR_VALUE_TYPE_BOOL;\n"
            "        zr_aot_destination->value.nativeObject.nativeBool = zr_aot_b_value;\n");
    if (hasDestinationLocal) {
        fprintf(file,
                "        zr_aot_b%u = (TZrBool)(zr_aot_b_value != 0u);\n",
                (unsigned)destinationSlot);
    }
    backend_aot_c_scalar_stack_copy_write_plain_tail(file);
}

TZrBool backend_aot_c_scalar_stack_copy_can_use_local_only(const SZrAotExecIrFunction *functionIr,
                                                           TZrUInt32 destinationSlot,
                                                           TZrUInt32 sourceSlot,
                                                           TZrUInt32 execInstructionIndex) {
    EZrStaticCType staticCType;
    EZrStaticCType sourceStaticCType;
    EZrStaticCType sourceLocalStaticCType;
    TZrBool hasSourceLocal = ZR_FALSE;

    if (functionIr == ZR_NULL || functionIr->function == ZR_NULL) {
        return ZR_FALSE;
    }

    sourceStaticCType = backend_aot_c_scalar_stack_copy_static_type_for_slot(functionIr->function, sourceSlot);
    sourceLocalStaticCType = backend_aot_c_scalar_stack_copy_static_type_from_locals(functionIr, sourceSlot);
    staticCType = backend_aot_c_scalar_stack_copy_static_type_for_slot(functionIr->function, destinationSlot);
    if (staticCType == ZR_STATIC_C_TYPE_DYNAMIC) {
        staticCType = sourceStaticCType;
    }
    if (staticCType == ZR_STATIC_C_TYPE_DYNAMIC) {
        staticCType = backend_aot_c_scalar_stack_copy_static_type_from_locals(functionIr, destinationSlot);
    }
    if (staticCType == ZR_STATIC_C_TYPE_DYNAMIC) {
        staticCType = sourceLocalStaticCType;
    }
    (void)backend_aot_c_scalar_stack_copy_prefer_available_source_type(
            functionIr,
            destinationSlot,
            sourceSlot,
            execInstructionIndex,
            ZR_FALSE,
            &staticCType,
            &hasSourceLocal);
    switch (staticCType) {
        case ZR_STATIC_C_TYPE_BOOL:
        case ZR_STATIC_C_TYPE_I64:
        case ZR_STATIC_C_TYPE_U64:
        case ZR_STATIC_C_TYPE_F64:
            if (hasSourceLocal &&
                backend_aot_c_scalar_stack_copy_destination_local_is_available(
                        functionIr, destinationSlot, staticCType) &&
                backend_aot_c_scalar_stack_copy_destination_can_remain_local_only(
                        functionIr, destinationSlot, execInstructionIndex, staticCType)) {
                return ZR_TRUE;
            }
            break;
        default:
            break;
    }

    if (sourceStaticCType != ZR_STATIC_C_TYPE_DYNAMIC &&
        sourceStaticCType != staticCType &&
        backend_aot_c_scalar_stack_copy_source_local_is_available(functionIr,
                                                                  sourceSlot,
                                                                  execInstructionIndex,
                                                                  sourceStaticCType) &&
        backend_aot_c_scalar_stack_copy_destination_local_is_available(
                functionIr, destinationSlot, sourceStaticCType) &&
        backend_aot_c_scalar_stack_copy_destination_can_remain_local_only(
                functionIr, destinationSlot, execInstructionIndex, sourceStaticCType)) {
        return ZR_TRUE;
    }

    if (sourceLocalStaticCType != ZR_STATIC_C_TYPE_DYNAMIC &&
        sourceLocalStaticCType != staticCType &&
        backend_aot_c_scalar_stack_copy_source_local_is_available(functionIr,
                                                                  sourceSlot,
                                                                  execInstructionIndex,
                                                                  sourceLocalStaticCType) &&
        backend_aot_c_scalar_stack_copy_destination_local_is_available(
                functionIr, destinationSlot, sourceLocalStaticCType) &&
        backend_aot_c_scalar_stack_copy_destination_can_remain_local_only(
                functionIr, destinationSlot, execInstructionIndex, sourceLocalStaticCType)) {
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

/* A local that every path sets proves that the slot holds a number, even when another block set it. */
static TZrBool backend_aot_c_scalar_stack_copy_has_current_source_local(const SZrAotExecIrFunction *functionIr,
                                                                         TZrUInt32 sourceSlot,
                                                                         TZrUInt32 execInstructionIndex) {
    static const EZrStaticCType types[] = {
            ZR_STATIC_C_TYPE_I64, ZR_STATIC_C_TYPE_U64, ZR_STATIC_C_TYPE_F64, ZR_STATIC_C_TYPE_BOOL};

    for (TZrUInt32 index = 0u; index < sizeof(types) / sizeof(types[0]); index++) {
        if (backend_aot_c_scalar_stack_copy_source_local_is_available(
                    functionIr, sourceSlot, execInstructionIndex, types[index])) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

TZrBool backend_aot_try_write_c_scalar_stack_copy(FILE *file,
                                                  const SZrAotExecIrFunction *functionIr,
                                                  TZrUInt32 destinationSlot,
                                                  TZrUInt32 sourceSlot,
                                                  TZrUInt32 execInstructionIndex,
                                                  TZrBool forceValueSlotWrite) {
    EZrStaticCType staticCType;
    EZrStaticCType sourceStaticCType;
    EZrStaticCType sourceLocalStaticCType;
    TZrBool hasSourceLocal;
    TZrBool sourceIsParameter;

    if (file == ZR_NULL || functionIr == ZR_NULL || functionIr->function == ZR_NULL) {
        return ZR_FALSE;
    }

    sourceIsParameter = backend_aot_c_scalar_stack_copy_source_slot_is_parameter(
            functionIr, sourceSlot);
    if (!sourceIsParameter &&
        !backend_aot_c_scalar_stack_copy_has_scalar_provenance_before(
                functionIr, sourceSlot, execInstructionIndex) &&
        !backend_aot_c_scalar_stack_copy_has_current_source_local(
                functionIr, sourceSlot, execInstructionIndex)) {
        return ZR_FALSE;
    }

    sourceStaticCType = backend_aot_c_scalar_stack_copy_static_type_for_slot(functionIr->function, sourceSlot);
    sourceLocalStaticCType = backend_aot_c_scalar_stack_copy_static_type_from_locals(functionIr, sourceSlot);
    staticCType = backend_aot_c_scalar_stack_copy_static_type_for_slot(functionIr->function, destinationSlot);
    if (staticCType == ZR_STATIC_C_TYPE_DYNAMIC) {
        staticCType = sourceStaticCType;
    }
    if (staticCType == ZR_STATIC_C_TYPE_DYNAMIC) {
        staticCType = backend_aot_c_scalar_stack_copy_static_type_from_locals(functionIr, destinationSlot);
    }
    if (staticCType == ZR_STATIC_C_TYPE_DYNAMIC) {
        staticCType = backend_aot_c_scalar_stack_copy_static_type_from_locals(functionIr, sourceSlot);
    }
    hasSourceLocal = backend_aot_c_scalar_stack_copy_source_local_is_available(functionIr,
                                                                              sourceSlot,
                                                                              execInstructionIndex,
                                                                              staticCType);
    if (!hasSourceLocal || forceValueSlotWrite) {
        (void)backend_aot_c_scalar_stack_copy_prefer_available_source_type(functionIr,
                                                                          destinationSlot,
                                                                          sourceSlot,
                                                                          execInstructionIndex,
                                                                          forceValueSlotWrite,
                                                                          &staticCType,
                                                                          &hasSourceLocal);
    }
    if (!hasSourceLocal &&
        sourceStaticCType != ZR_STATIC_C_TYPE_DYNAMIC &&
        sourceStaticCType != staticCType &&
        backend_aot_c_scalar_stack_copy_source_local_is_available(functionIr,
                                                                  sourceSlot,
                                                                  execInstructionIndex,
                                                                  sourceStaticCType) &&
        backend_aot_c_scalar_stack_copy_destination_local_is_available(
                functionIr, destinationSlot, sourceStaticCType)) {
        staticCType = sourceStaticCType;
        hasSourceLocal = ZR_TRUE;
    }
    if (!hasSourceLocal &&
        sourceLocalStaticCType != ZR_STATIC_C_TYPE_DYNAMIC &&
        sourceLocalStaticCType != staticCType &&
        backend_aot_c_scalar_stack_copy_source_local_is_available(functionIr,
                                                                  sourceSlot,
                                                                  execInstructionIndex,
                                                                  sourceLocalStaticCType) &&
        backend_aot_c_scalar_stack_copy_destination_local_is_available(
                functionIr, destinationSlot, sourceLocalStaticCType)) {
        staticCType = sourceLocalStaticCType;
        hasSourceLocal = ZR_TRUE;
    }
    forceValueSlotWrite = (TZrBool)(
            forceValueSlotWrite ||
            !backend_aot_c_scalar_stack_copy_destination_can_remain_local_only(
                    functionIr, destinationSlot, execInstructionIndex, staticCType));
    if (forceValueSlotWrite) {
        (void)backend_aot_c_scalar_stack_copy_prefer_available_source_type(functionIr,
                                                                          destinationSlot,
                                                                          sourceSlot,
                                                                          execInstructionIndex,
                                                                          forceValueSlotWrite,
                                                                          &staticCType,
                                                                          &hasSourceLocal);
    }
    if (!hasSourceLocal) {
        /* A parameter slot can later hold an unrelated local. Only its own
         * parameter declaration licenses a guarded scalar read at entry. */
        if (!sourceIsParameter) return ZR_FALSE;
        staticCType = backend_aot_c_scalar_stack_copy_parameter_static_type(functionIr->function, sourceSlot);
        if (staticCType == ZR_STATIC_C_TYPE_DYNAMIC) return ZR_FALSE;
        forceValueSlotWrite = ZR_TRUE;
    }

    switch (staticCType) {
        case ZR_STATIC_C_TYPE_BOOL:
            backend_aot_write_c_scalar_stack_copy_bool(
                    file,
                    destinationSlot,
                    sourceSlot,
                    hasSourceLocal,
                    backend_aot_c_scalar_stack_copy_destination_local_is_available(
                            functionIr, destinationSlot, staticCType),
                    forceValueSlotWrite);
            return ZR_TRUE;
        case ZR_STATIC_C_TYPE_I64:
            backend_aot_write_c_scalar_stack_copy_i64(
                    file,
                    destinationSlot,
                    sourceSlot,
                    hasSourceLocal,
                    backend_aot_c_scalar_stack_copy_destination_local_is_available(
                            functionIr, destinationSlot, staticCType),
                    forceValueSlotWrite);
            return ZR_TRUE;
        case ZR_STATIC_C_TYPE_U64:
            backend_aot_write_c_scalar_stack_copy_u64(
                    file,
                    destinationSlot,
                    sourceSlot,
                    hasSourceLocal,
                    backend_aot_c_scalar_stack_copy_destination_local_is_available(
                            functionIr, destinationSlot, staticCType),
                    forceValueSlotWrite);
            return ZR_TRUE;
        case ZR_STATIC_C_TYPE_F64:
            backend_aot_write_c_scalar_stack_copy_f64(
                    file,
                    destinationSlot,
                    sourceSlot,
                    hasSourceLocal,
                    backend_aot_c_scalar_stack_copy_destination_local_is_available(
                            functionIr, destinationSlot, staticCType),
                    forceValueSlotWrite);
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}
