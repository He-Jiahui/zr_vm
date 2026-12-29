#include "backend_aot/backend_aot_c_scalar_locals.h"

#include <stdlib.h>
#include <string.h>

#include "backend_aot/backend_aot_c_emitter.h"
#include "backend_aot/backend_aot_c_scalar_call_result.h"
#include "backend_aot/backend_aot_c_scalar_stack_copy.h"
#include "backend_aot/backend_aot_c_operand_slots.h"
#include "compiler/semantic/compiler_semir.h"
#include "backend_aot/backend_aot_internal.h"

#include "zr_vm_core/closure.h"
#include "zr_vm_core/function_identity.h"
#include "zr_vm_core/string.h"
#include "zr_vm_common/zr_meta_conf.h"

/* 候选类型可暂时并存；只有路径合流后仍能证明的位才可直接读取。 */
typedef enum EZrAotScalarLocalKind {
    ZR_AOT_SCALAR_LOCAL_KIND_NONE = 0,
    ZR_AOT_SCALAR_LOCAL_KIND_BOOL = 1u << 0,
    ZR_AOT_SCALAR_LOCAL_KIND_I64 = 1u << 1,
    ZR_AOT_SCALAR_LOCAL_KIND_U64 = 1u << 2,
    ZR_AOT_SCALAR_LOCAL_KIND_F64 = 1u << 3
} EZrAotScalarLocalKind;

static TZrBool backend_aot_c_scalar_locals_kind_is_single_primitive(EZrAotScalarLocalKind kind) {
    return (TZrBool)(kind == ZR_AOT_SCALAR_LOCAL_KIND_BOOL ||
                     kind == ZR_AOT_SCALAR_LOCAL_KIND_I64 ||
                     kind == ZR_AOT_SCALAR_LOCAL_KIND_U64 ||
                     kind == ZR_AOT_SCALAR_LOCAL_KIND_F64);
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_single_primitive_kind(
        EZrAotScalarLocalKind kind) {
    EZrAotScalarLocalKind primitiveKind = (EZrAotScalarLocalKind)(
            kind &
            (ZR_AOT_SCALAR_LOCAL_KIND_BOOL |
             ZR_AOT_SCALAR_LOCAL_KIND_I64 |
             ZR_AOT_SCALAR_LOCAL_KIND_U64 |
             ZR_AOT_SCALAR_LOCAL_KIND_F64));

    if (!backend_aot_c_scalar_locals_kind_is_single_primitive(primitiveKind)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }
    return primitiveKind;
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_static_type(EZrStaticCType staticCType) {
    switch (staticCType) {
        case ZR_STATIC_C_TYPE_BOOL:
            return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
        case ZR_STATIC_C_TYPE_I8:
        case ZR_STATIC_C_TYPE_I16:
        case ZR_STATIC_C_TYPE_I32:
        case ZR_STATIC_C_TYPE_I64:
            return ZR_AOT_SCALAR_LOCAL_KIND_I64;
        case ZR_STATIC_C_TYPE_U8:
        case ZR_STATIC_C_TYPE_U16:
        case ZR_STATIC_C_TYPE_U32:
        case ZR_STATIC_C_TYPE_U64:
            return ZR_AOT_SCALAR_LOCAL_KIND_U64;
        case ZR_STATIC_C_TYPE_F32:
        case ZR_STATIC_C_TYPE_F64:
            return ZR_AOT_SCALAR_LOCAL_KIND_F64;
        default:
            return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_type_ref(
        const SZrFunctionTypedTypeRef *typeRef) {
    EZrAotScalarLocalKind kind;

    if (typeRef == ZR_NULL ||
        typeRef->ownershipQualifier != ZR_OWNERSHIP_QUALIFIER_NONE) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    kind = backend_aot_c_scalar_locals_kind_from_static_type(typeRef->staticCType);
    if (kind != ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
        return kind;
    }

    switch (typeRef->baseType) {
        case ZR_VALUE_TYPE_BOOL:
            return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
        case ZR_VALUE_TYPE_INT8:
        case ZR_VALUE_TYPE_INT16:
        case ZR_VALUE_TYPE_INT32:
        case ZR_VALUE_TYPE_INT64:
            return ZR_AOT_SCALAR_LOCAL_KIND_I64;
        case ZR_VALUE_TYPE_UINT8:
        case ZR_VALUE_TYPE_UINT16:
        case ZR_VALUE_TYPE_UINT32:
        case ZR_VALUE_TYPE_UINT64:
            return ZR_AOT_SCALAR_LOCAL_KIND_U64;
        case ZR_VALUE_TYPE_FLOAT:
        case ZR_VALUE_TYPE_DOUBLE:
            return ZR_AOT_SCALAR_LOCAL_KIND_F64;
        default:
            return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }
}

static TZrBool backend_aot_c_scalar_locals_slot_is_valid(TZrUInt32 slot) {
    return slot != UINT32_MAX;
}

static TZrBool backend_aot_c_scalar_locals_record_slot_changed(EZrAotScalarLocalKind *slotKinds,
                                                               TZrUInt32 slotCount,
                                                               TZrUInt32 slot,
                                                               EZrAotScalarLocalKind kind);

static void backend_aot_c_scalar_locals_record_slot(EZrAotScalarLocalKind *slotKinds,
                                                    TZrUInt32 slotCount,
                                                    TZrUInt32 slot,
                                                    EZrAotScalarLocalKind kind) {
    (void)backend_aot_c_scalar_locals_record_slot_changed(slotKinds, slotCount, slot, kind);
}

static void backend_aot_c_scalar_locals_set_slot(EZrAotScalarLocalKind *slotKinds,
                                                 TZrUInt32 slotCount,
                                                 TZrUInt32 slot,
                                                 EZrAotScalarLocalKind kind) {
    if (slotKinds == ZR_NULL ||
        !backend_aot_c_scalar_locals_slot_is_valid(slot) ||
        slot >= slotCount) {
        return;
    }

    slotKinds[slot] = kind;
}

static TZrBool backend_aot_c_scalar_locals_record_slot_changed(EZrAotScalarLocalKind *slotKinds,
                                                               TZrUInt32 slotCount,
                                                               TZrUInt32 slot,
                                                               EZrAotScalarLocalKind kind) {
    EZrAotScalarLocalKind previousKind;
    EZrAotScalarLocalKind nextKind;

    if (slotKinds == ZR_NULL ||
        kind == ZR_AOT_SCALAR_LOCAL_KIND_NONE ||
        !backend_aot_c_scalar_locals_slot_is_valid(slot) ||
        slot >= slotCount) {
        return ZR_FALSE;
    }

    previousKind = slotKinds[slot];
    nextKind = (EZrAotScalarLocalKind)(previousKind | kind);
    slotKinds[slot] = nextKind;
    return (TZrBool)(nextKind != previousKind);
}

static void backend_aot_c_scalar_locals_record_typed_locals(EZrAotScalarLocalKind *slotKinds,
                                                            TZrUInt32 slotCount,
                                                            const SZrFunction *function) {
    TZrUInt32 bindingIndex;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->typedLocalBindings == ZR_NULL) {
        return;
    }

    for (bindingIndex = 0u; bindingIndex < function->typedLocalBindingLength; bindingIndex++) {
        const SZrFunctionTypedLocalBinding *binding = &function->typedLocalBindings[bindingIndex];
        EZrAotScalarLocalKind kind = backend_aot_c_scalar_locals_kind_from_type_ref(&binding->type);
        backend_aot_c_scalar_locals_record_slot(slotKinds, slotCount, binding->stackSlot, kind);
    }
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_for_semir_instruction(
        const SZrFunction *function,
        const SZrSemIrInstruction *instruction) {
    if (function == ZR_NULL ||
        instruction == ZR_NULL ||
        function->semIrTypeTable == ZR_NULL ||
        instruction->typeTableIndex >= function->semIrTypeTableLength) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    return backend_aot_c_scalar_locals_kind_from_type_ref(&function->semIrTypeTable[instruction->typeTableIndex]);
}

static void backend_aot_c_scalar_locals_record_semir(EZrAotScalarLocalKind *slotKinds,
                                                     TZrUInt32 slotCount,
                                                     const SZrFunction *function) {
    TZrUInt32 instructionIndex;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->semIrInstructions == ZR_NULL) {
        return;
    }

    for (instructionIndex = 0u; instructionIndex < function->semIrInstructionLength; instructionIndex++) {
        const SZrSemIrInstruction *instruction = &function->semIrInstructions[instructionIndex];
        EZrAotScalarLocalKind kind = backend_aot_c_scalar_locals_kind_for_semir_instruction(function, instruction);
        backend_aot_c_scalar_locals_record_slot(slotKinds, slotCount, instruction->destinationSlot, kind);
    }
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_conversion_opcode(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_OP_TO_BOOL:
            return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
        case ZR_INSTRUCTION_OP_TO_INT:
        case ZR_INSTRUCTION_OP_TO_INT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_INT_UNSIGNED:
            return ZR_AOT_SCALAR_LOCAL_KIND_I64;
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_UINT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_UINT_SIGNED:
            return ZR_AOT_SCALAR_LOCAL_KIND_U64;
        case ZR_INSTRUCTION_OP_TO_FLOAT:
        case ZR_INSTRUCTION_OP_TO_FLOAT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT_UNSIGNED:
            return ZR_AOT_SCALAR_LOCAL_KIND_F64;
        default:
            return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_power_opcode(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_OP_POW_SIGNED:
            return ZR_AOT_SCALAR_LOCAL_KIND_I64;
        case ZR_INSTRUCTION_OP_POW_UNSIGNED:
            return ZR_AOT_SCALAR_LOCAL_KIND_U64;
        case ZR_INSTRUCTION_OP_POW_FLOAT:
            return ZR_AOT_SCALAR_LOCAL_KIND_F64;
        default:
            return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_result_opcode(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_OP_ADD_SIGNED:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_NEG_SIGNED:
        case ZR_INSTRUCTION_OP_SUB_SIGNED:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED:
        case ZR_INSTRUCTION_OP_MOD_SIGNED:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_LOAD_CONST:
            return ZR_AOT_SCALAR_LOCAL_KIND_I64;

        case ZR_INSTRUCTION_OP_ADD_UNSIGNED:
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_UNSIGNED:
        case ZR_INSTRUCTION_OP_DIV_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_DIV_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MOD_UNSIGNED:
        case ZR_INSTRUCTION_OP_MOD_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_MOD_UNSIGNED_CONST_PLAIN_DEST:
            return ZR_AOT_SCALAR_LOCAL_KIND_U64;

        case ZR_INSTRUCTION_OP_ADD_FLOAT:
        case ZR_INSTRUCTION_OP_NEG_FLOAT:
        case ZR_INSTRUCTION_OP_SUB_FLOAT:
        case ZR_INSTRUCTION_OP_MUL_FLOAT:
        case ZR_INSTRUCTION_OP_DIV_FLOAT:
        case ZR_INSTRUCTION_OP_MOD_FLOAT:
            return ZR_AOT_SCALAR_LOCAL_KIND_F64;

        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_FLOAT:
        case ZR_INSTRUCTION_ENUM(LOGICAL_AND):
        case ZR_INSTRUCTION_ENUM(LOGICAL_OR):
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_STRING):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_STRING):
            return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;

        default:
            return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_stack_copy(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_call_with_stack_arguments(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(FUNCTION_CALL):
        case ZR_INSTRUCTION_ENUM(FUNCTION_CALL_SPREAD):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL_RECV_U8):
        case ZR_INSTRUCTION_ENUM(FUNCTION_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(DYN_CALL):
        case ZR_INSTRUCTION_ENUM(DYN_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(META_CALL):
        case ZR_INSTRUCTION_ENUM(META_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_TAIL_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_META_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_META_CALL_CACHED):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_CACHED):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_CACHED):
        case ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_CACHED):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_instruction_reads_call_argument_slot(
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    TZrUInt32 functionSlot;
    TZrUInt32 argumentCount;

    if (instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_instruction_is_call_with_stack_arguments(
                (EZrInstructionCode)instruction->instruction.operationCode)) {
        return ZR_FALSE;
    }

    if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL)) {
        return slot > instruction->instruction.operandExtra;
    }
    if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8)) {
        return slot == instruction->instruction.operand.operand0[1] ||
               slot == instruction->instruction.operand.operand0[2] ||
               slot == instruction->instruction.operandExtra + 1u ||
               slot == instruction->instruction.operandExtra + 2u;
    }
    if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL)) {
        functionSlot = instruction->instruction.operandExtra;
        argumentCount = instruction->instruction.operand.operand1[1];
    } else if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL_RECV_U8)) {
        if (slot == instruction->instruction.operand.operand0[1]) {
            return ZR_TRUE;
        }
        functionSlot = instruction->instruction.operandExtra;
        argumentCount = instruction->instruction.operand.operand0[2];
    } else if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SUPER_META_CALL_NO_ARGS) ||
               instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_NO_ARGS)) {
        return ZR_FALSE;
    } else if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_CACHED) ||
               instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_CACHED)) {
        /* Operand B is a cache index, and dynamic calls have arbitrary arity.
         * Conservatively materialize later slots, as for KNOWN_VM_MEMBER_CALL. */
        return slot > instruction->instruction.operand.operand1[0];
    } else if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SUPER_META_CALL_CACHED) ||
               instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_CACHED)) {
        functionSlot = instruction->instruction.operand.operand1[0];
        argumentCount = ZR_META_CALL_MAX_ARGUMENTS;
    } else {
        functionSlot = instruction->instruction.operand.operand1[0];
        argumentCount = instruction->instruction.operand.operand1[1];
        if (instruction->instruction.operationCode ==
            ZR_INSTRUCTION_ENUM(FUNCTION_CALL_SPREAD)) {
            argumentCount++;
        }
    }
    return (TZrBool)(argumentCount > 0u &&
                     slot > functionSlot &&
                     slot - functionSlot <= argumentCount);
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_call_result_write(EZrInstructionCode opcode) {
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
        case ZR_INSTRUCTION_ENUM(FUNCTION_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_TAIL_CALL):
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

static TZrBool backend_aot_c_scalar_locals_instruction_can_write_typed_direct_call_result(
        EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(FUNCTION_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_CALL):
        case ZR_INSTRUCTION_ENUM(DYN_CALL):
        case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_CALL_NO_ARGS):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_slot_is_call_result_destination(const SZrFunction *function,
                                                                           TZrUInt32 slot) {
    TZrUInt32 instructionIndex;

    if (function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return ZR_FALSE;
    }

    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        if (backend_aot_c_scalar_locals_instruction_is_call_result_write(opcode) &&
            instruction->instruction.operandExtra == slot) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_instruction_replaces_call_result_slot(
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (opcode == ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL) ||
        opcode == ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8)) {
        return ZR_FALSE;
    }
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL):
            return (TZrBool)(instruction->instruction.operandExtra == slot);
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2):
            return (TZrBool)(instruction->instruction.operandExtra == slot ||
                             instruction->instruction.operand.operand1[0] == slot);
        default:
            break;
    }

    if (instruction->instruction.operandExtra != slot) {
        return ZR_FALSE;
    }

    return (TZrBool)(backend_aot_c_scalar_locals_instruction_is_call_result_write(opcode) ||
                     backend_aot_c_scalar_locals_instruction_is_stack_copy(opcode) ||
                     opcode == ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL) ||
                     opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL) ||
                     opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT) ||
                     opcode == ZR_INSTRUCTION_OP_GET_CONSTANT ||
                     backend_aot_c_scalar_locals_kind_from_result_opcode(opcode) !=
                             ZR_AOT_SCALAR_LOCAL_KIND_NONE ||
                     backend_aot_c_scalar_locals_kind_from_conversion_opcode(opcode) !=
                             ZR_AOT_SCALAR_LOCAL_KIND_NONE ||
                     backend_aot_c_scalar_locals_kind_from_power_opcode(opcode) !=
                             ZR_AOT_SCALAR_LOCAL_KIND_NONE);
}

static const SZrTypeValue *backend_aot_c_scalar_locals_get_constant_value(const SZrFunction *function,
                                                                          TZrInt32 constantIndex);

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_immediate_constant(
        const SZrTypeValue *constantValue);

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_semir_kind_for_exec_destination(
        const SZrFunction *function,
        TZrUInt32 execInstructionIndex,
        TZrUInt32 destinationSlot);

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
        const SZrFunction *function,
        TZrUInt32 endInstructionIndex,
        TZrUInt32 slot,
        TZrUInt32 recursionDepth);

static TZrBool backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(const TZrInstruction *instruction,
                                                                                TZrUInt32 slot);
static TZrBool backend_aot_c_scalar_locals_instruction_resets_slot(const TZrInstruction *instruction,
                                                                   TZrUInt32 slot);
static TZrBool backend_aot_c_scalar_locals_instruction_overwrites_slot(const TZrInstruction *instruction,
                                                                       TZrUInt32 slot);

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_stack_copy_operand_consumer_kind(
        const TZrInstruction *instruction,
        TZrUInt32 slot,
        EZrAotScalarLocalKind candidateKind,
        const EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount);

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_truthiness_consumer_kind(
        EZrAotScalarLocalKind candidateKind) {
    EZrAotScalarLocalKind primitiveKind = (EZrAotScalarLocalKind)(
            candidateKind &
            (ZR_AOT_SCALAR_LOCAL_KIND_BOOL |
             ZR_AOT_SCALAR_LOCAL_KIND_I64 |
             ZR_AOT_SCALAR_LOCAL_KIND_U64 |
             ZR_AOT_SCALAR_LOCAL_KIND_F64));

    return primitiveKind != ZR_AOT_SCALAR_LOCAL_KIND_NONE
                   ? primitiveKind
                   : ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
}

static const SZrFunction *backend_aot_c_scalar_locals_function_from_constant_value(
        const SZrTypeValue *value) {
    SZrRawObject *rawObject;

    if (value == ZR_NULL || value->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    rawObject = value->value.object;
    switch (value->type) {
        case ZR_VALUE_TYPE_FUNCTION:
            if (value->isNative || rawObject->type != ZR_RAW_OBJECT_TYPE_FUNCTION) {
                return ZR_NULL;
            }
            return (const SZrFunction *)rawObject;

        case ZR_VALUE_TYPE_CLOSURE:
            if (rawObject->type != ZR_RAW_OBJECT_TYPE_CLOSURE) {
                return ZR_NULL;
            }
            if (value->isNative) {
                const SZrClosureNative *nativeClosure = (const SZrClosureNative *)rawObject;
                return nativeClosure->aotShimFunction;
            }
            {
                const SZrClosure *closure = (const SZrClosure *)rawObject;
                return closure->function;
            }

        default:
            return ZR_NULL;
    }
}

static TZrBool backend_aot_c_scalar_locals_function_matches_inline_child(
        const SZrFunction *left,
        const SZrFunction *right) {
    return ZrCore_Function_HasSameDefinition(left, right);
}

static const SZrFunction *backend_aot_c_scalar_locals_child_function_for_resolved_constant(
        const SZrFunction *function,
        const SZrFunction *constantFunction) {
    TZrUInt32 childIndex;

    if (function == ZR_NULL ||
        constantFunction == ZR_NULL ||
        function->childFunctionList == ZR_NULL) {
        return ZR_NULL;
    }

    for (childIndex = 0u; childIndex < function->childFunctionLength; childIndex++) {
        const SZrFunction *childFunction = &function->childFunctionList[childIndex];
        if (childFunction == constantFunction ||
            backend_aot_c_scalar_locals_function_matches_inline_child(
                    constantFunction, childFunction)) {
            return childFunction;
        }
    }

    return ZR_NULL;
}

static const SZrFunction *backend_aot_c_scalar_locals_child_function_for_constant(
        const SZrFunction *function,
        TZrInt32 constantIndex) {
    const SZrTypeValue *constantValue;
    const SZrFunction *constantFunction;
    const SZrFunction *childFunction;

    constantValue = backend_aot_c_scalar_locals_get_constant_value(function, constantIndex);
    constantFunction = backend_aot_c_scalar_locals_function_from_constant_value(constantValue);
    if (constantFunction != ZR_NULL) {
        childFunction = backend_aot_c_scalar_locals_child_function_for_resolved_constant(
                function, constantFunction);
        return childFunction != ZR_NULL ? childFunction : constantFunction;
    }

    if (function == ZR_NULL ||
        constantValue == ZR_NULL ||
        (constantValue->type != ZR_VALUE_TYPE_FUNCTION &&
         constantValue->type != ZR_VALUE_TYPE_CLOSURE) ||
        constantIndex < 0 ||
        function->childFunctionList == ZR_NULL ||
        (TZrUInt32)constantIndex >= function->childFunctionLength) {
        return ZR_NULL;
    }

    return &function->childFunctionList[(TZrUInt32)constantIndex];
}

static const SZrFunction *backend_aot_c_scalar_locals_child_function_for_index(
        const SZrFunction *function,
        TZrUInt32 childFunctionIndex) {
    if (function == ZR_NULL ||
        function->childFunctionList == ZR_NULL ||
        childFunctionIndex >= function->childFunctionLength) {
        return ZR_NULL;
    }

    return &function->childFunctionList[childFunctionIndex];
}

static const SZrFunction *backend_aot_c_scalar_locals_child_function_for_stack_slot(
        const SZrFunction *function,
        TZrUInt32 stackSlot) {
    TZrUInt32 bindingIndex;

    if (function == ZR_NULL || function->childFunctionList == ZR_NULL) {
        return ZR_NULL;
    }

    if (function->topLevelCallableBindings != ZR_NULL) {
        for (bindingIndex = 0u;
             bindingIndex < function->topLevelCallableBindingLength;
             bindingIndex++) {
            const SZrFunctionTopLevelCallableBinding *binding =
                    &function->topLevelCallableBindings[bindingIndex];
            if (binding->stackSlot == stackSlot &&
                binding->callableChildIndex != ZR_FUNCTION_CALLABLE_CHILD_INDEX_NONE &&
                binding->callableChildIndex < function->childFunctionLength) {
                return &function->childFunctionList[binding->callableChildIndex];
            }
        }
    }

    if (function->exportedVariables != ZR_NULL) {
        for (bindingIndex = 0u;
             bindingIndex < function->exportedVariableLength;
             bindingIndex++) {
            const SZrFunctionExportedVariable *binding = &function->exportedVariables[bindingIndex];
            if (binding->stackSlot == stackSlot &&
                binding->callableChildIndex != ZR_FUNCTION_CALLABLE_CHILD_INDEX_NONE &&
                binding->callableChildIndex < function->childFunctionLength) {
                return &function->childFunctionList[binding->callableChildIndex];
            }
        }
    }

    return ZR_NULL;
}

static const SZrFunction *backend_aot_c_scalar_locals_resolve_callable_slot_function_before_instruction(
        const SZrFunction *function,
        TZrUInt32 instructionLimit,
        TZrUInt32 slotIndex,
        TZrUInt32 recursionDepth) {
    TZrUInt32 scanIndex;
    const SZrFunction *boundChildFunction;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        recursionDepth > function->instructionsLength) {
        return ZR_NULL;
    }

    boundChildFunction = backend_aot_c_scalar_locals_child_function_for_stack_slot(function, slotIndex);
    if (boundChildFunction != ZR_NULL) {
        return boundChildFunction;
    }

    for (scanIndex = instructionLimit; scanIndex > 0u; scanIndex--) {
        const TZrInstruction *instruction = &function->instructionsList[scanIndex - 1u];
        TZrUInt32 destinationSlot = instruction->instruction.operandExtra;

        if (destinationSlot != slotIndex) {
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_is_stack_copy(
                    (EZrInstructionCode)instruction->instruction.operationCode)) {
            TZrInt32 sourceSlotSigned = instruction->instruction.operand.operand2[0];
            if (sourceSlotSigned < 0 || (TZrUInt32)sourceSlotSigned == slotIndex) {
                return ZR_NULL;
            }
            return backend_aot_c_scalar_locals_resolve_callable_slot_function_before_instruction(
                    function,
                    scanIndex - 1u,
                    (TZrUInt32)sourceSlotSigned,
                    recursionDepth + 1u);
        }

        switch ((EZrInstructionCode)instruction->instruction.operationCode) {
            case ZR_INSTRUCTION_ENUM(GET_CLOSURE):
            case ZR_INSTRUCTION_ENUM(GETUPVAL): {
                TZrUInt32 closureIndex = instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(GETUPVAL)
                        ? instruction->instruction.operand.operand1[0]
                        : (TZrUInt32)instruction->instruction.operand.operand2[0];
                const SZrFunction *owner = function;
                while (owner->ownerFunction != ZR_NULL && owner->closureValueList != ZR_NULL &&
                       closureIndex < owner->closureValueLength) {
                    const SZrFunctionClosureVariable *capture = &owner->closureValueList[closureIndex];
                    owner = owner->ownerFunction;
                    if (capture->inStack) {
                        return backend_aot_c_scalar_locals_child_function_for_stack_slot(owner, capture->index);
                    }
                    closureIndex = capture->index;
                }
                return ZR_NULL;
            }
            case ZR_INSTRUCTION_ENUM(GET_CONSTANT):
                return backend_aot_c_scalar_locals_child_function_for_constant(
                        function, instruction->instruction.operand.operand2[0]);

            case ZR_INSTRUCTION_ENUM(CREATE_CLOSURE):
                return backend_aot_c_scalar_locals_child_function_for_constant(
                        function, (TZrInt32)instruction->instruction.operand.operand1[0]);

            case ZR_INSTRUCTION_ENUM(GET_SUB_FUNCTION):
                return backend_aot_c_scalar_locals_child_function_for_index(
                        function, instruction->instruction.operand.operand1[0]);

            default:
                if (backend_aot_c_scalar_locals_instruction_replaces_call_result_slot(
                            instruction, slotIndex)) {
                    return ZR_NULL;
                }
                continue;
        }
    }

    return ZR_NULL;
}

static TZrBool backend_aot_c_scalar_locals_call_result_has_no_arguments(
        const TZrInstruction *instruction) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_CACHED):
            return ZR_TRUE;
        default:
            break;
    }

    return (TZrBool)(backend_aot_c_scalar_locals_instruction_is_call_result_write(opcode) &&
                     instruction->instruction.operand.operand1[1] == 0u);
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_no_arg_callable_return(
        const SZrFunction *calleeFunction) {
    if (calleeFunction == ZR_NULL) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    if (backend_aot_c_can_emit_typed_bool_no_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
    }
    if (backend_aot_c_can_emit_typed_i64_no_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_I64;
    }
    if (backend_aot_c_can_emit_typed_u64_no_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_U64;
    }
    if (backend_aot_c_can_emit_typed_f64_no_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_F64;
    }

    return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_one_arg_callable_return(
        const SZrFunction *calleeFunction) {
    if (calleeFunction == ZR_NULL) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    if (backend_aot_c_can_emit_typed_bool_one_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
    }
    if (backend_aot_c_can_emit_typed_i64_one_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_I64;
    }
    if (backend_aot_c_can_emit_typed_u64_one_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_U64;
    }
    if (backend_aot_c_can_emit_typed_f64_one_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_F64;
    }

    return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_two_arg_callable_return(
        const SZrFunction *calleeFunction) {
    if (calleeFunction == ZR_NULL) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    if (backend_aot_c_can_emit_typed_bool_two_arg_thunk(calleeFunction) ||
        backend_aot_c_can_emit_typed_bool_i64_two_arg_thunk(calleeFunction) ||
        backend_aot_c_can_emit_typed_bool_u64_two_arg_thunk(calleeFunction) ||
        backend_aot_c_can_emit_typed_bool_f64_two_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
    }
    if (backend_aot_c_can_emit_typed_i64_two_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_I64;
    }
    if (backend_aot_c_can_emit_typed_u64_two_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_U64;
    }
    if (backend_aot_c_can_emit_typed_f64_two_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_F64;
    }

    return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_three_arg_callable_return(
        const SZrFunction *calleeFunction) {
    if (calleeFunction == ZR_NULL) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    if (backend_aot_c_can_emit_typed_bool_three_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
    }
    if (backend_aot_c_can_emit_typed_i64_three_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_I64;
    }
    if (backend_aot_c_can_emit_typed_u64_three_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_U64;
    }
    if (backend_aot_c_can_emit_typed_f64_three_arg_thunk(calleeFunction)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_F64;
    }

    return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
}

/* Member-call operand1[0] identifies a receiver/member encoding, not a local
 * containing the callee. Treat it as unresolved until the binding proves it. */
static const SZrFunction *scalar_call_result_callee(const SZrFunction *f, TZrUInt32 pc) {
    const TZrInstruction *op = &f->instructionsList[pc];
    switch (op->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL_RECV_U8):
            return ZR_NULL;
        default:
            return backend_aot_c_scalar_locals_resolve_callable_slot_function_before_instruction(
                    f, pc, op->instruction.operand.operand1[0], 0u);
    }
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_call_result_callee(
        const SZrFunction *function,
        TZrUInt32 callInstructionIndex) {
    const TZrInstruction *instruction;
    const SZrFunction *calleeFunction;
    TZrUInt32 argumentCount;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        callInstructionIndex >= function->instructionsLength) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    instruction = &function->instructionsList[callInstructionIndex];
    if (!backend_aot_c_scalar_locals_instruction_is_call_result_write(
                (EZrInstructionCode)instruction->instruction.operationCode)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    argumentCount = backend_aot_c_scalar_locals_call_result_has_no_arguments(instruction)
                            ? 0u
                            : instruction->instruction.operand.operand1[1];
    if (argumentCount > 3u) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    calleeFunction = scalar_call_result_callee(function, callInstructionIndex);
    switch (argumentCount) {
        case 0u:
            return backend_aot_c_scalar_locals_kind_from_no_arg_callable_return(calleeFunction);
        case 1u:
            return backend_aot_c_scalar_locals_kind_from_one_arg_callable_return(calleeFunction);
        case 2u:
            return backend_aot_c_scalar_locals_kind_from_two_arg_callable_return(calleeFunction);
        case 3u:
            return backend_aot_c_scalar_locals_kind_from_three_arg_callable_return(calleeFunction);
        default:
            break;
    }
    return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_constant_slot_kind_before_instruction(
        const SZrFunction *function,
        TZrUInt32 endInstructionIndex,
        TZrUInt32 slot) {
    TZrUInt32 instructionIndex;
    EZrAotScalarLocalKind kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;

    if (function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    for (instructionIndex = 0u;
         instructionIndex < endInstructionIndex && instructionIndex < function->instructionsLength;
         instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if (opcode == ZR_INSTRUCTION_OP_GET_CONSTANT &&
            instruction->instruction.operandExtra == slot) {
            kind = backend_aot_c_scalar_locals_kind_from_immediate_constant(
                    backend_aot_c_scalar_locals_get_constant_value(
                            function, instruction->instruction.operand.operand2[0]));
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot)) {
            kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;
        }
    }

    return kind;
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_stack_copy_source_constant_kind_before_instruction(
        const SZrFunction *function,
        TZrUInt32 endInstructionIndex,
        TZrUInt32 destinationSlot) {
    TZrUInt32 instructionIndex;
    EZrAotScalarLocalKind kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;

    if (function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    for (instructionIndex = 0u;
         instructionIndex < endInstructionIndex && instructionIndex < function->instructionsLength;
         instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrInt32 sourceSlotSigned = instruction->instruction.operand.operand2[0];

        if (backend_aot_c_scalar_locals_instruction_is_stack_copy(opcode) &&
            instruction->instruction.operandExtra == destinationSlot &&
            sourceSlotSigned >= 0) {
            kind = backend_aot_c_scalar_locals_constant_slot_kind_before_instruction(
                    function, instructionIndex, (TZrUInt32)sourceSlotSigned);
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, destinationSlot)) {
            kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;
        }
    }

    return kind;
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_f64_value_kind_before_instruction(
        const SZrFunction *function,
        TZrUInt32 endInstructionIndex,
        TZrUInt32 slot,
        TZrUInt32 recursionDepth) {
    TZrUInt32 instructionIndex;
    EZrAotScalarLocalKind kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        recursionDepth > function->instructionsLength) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    for (instructionIndex = 0u;
         instructionIndex < endInstructionIndex && instructionIndex < function->instructionsLength;
         instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 destinationSlot = instruction->instruction.operandExtra;

        if (opcode == ZR_INSTRUCTION_OP_GET_CONSTANT && destinationSlot == slot) {
            kind = backend_aot_c_scalar_locals_kind_from_immediate_constant(
                    backend_aot_c_scalar_locals_get_constant_value(
                            function, instruction->instruction.operand.operand2[0]));
            kind = (kind == ZR_AOT_SCALAR_LOCAL_KIND_F64) ? kind : ZR_AOT_SCALAR_LOCAL_KIND_NONE;
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_is_stack_copy(opcode) && destinationSlot == slot) {
            TZrInt32 sourceSlotSigned = instruction->instruction.operand.operand2[0];
            if (sourceSlotSigned < 0 || (TZrUInt32)sourceSlotSigned == slot) {
                kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;
                continue;
            }

            kind = backend_aot_c_scalar_locals_f64_value_kind_before_instruction(
                    function,
                    instructionIndex,
                    (TZrUInt32)sourceSlotSigned,
                    recursionDepth + 1u);
            continue;
        }

        if ((opcode == ZR_INSTRUCTION_ENUM(ADD) ||
             opcode == ZR_INSTRUCTION_ENUM(SUB) ||
             opcode == ZR_INSTRUCTION_ENUM(MUL) ||
             opcode == ZR_INSTRUCTION_ENUM(DIV) ||
             opcode == ZR_INSTRUCTION_ENUM(MOD)) &&
            destinationSlot == slot) {
            TZrUInt32 leftSlot = instruction->instruction.operand.operand1[0];
            TZrUInt32 rightSlot = instruction->instruction.operand.operand1[1];
            EZrAotScalarLocalKind leftKind = backend_aot_c_scalar_locals_f64_value_kind_before_instruction(
                    function, instructionIndex, leftSlot, recursionDepth + 1u);
            EZrAotScalarLocalKind rightKind = backend_aot_c_scalar_locals_f64_value_kind_before_instruction(
                    function, instructionIndex, rightSlot, recursionDepth + 1u);
            EZrAotScalarLocalKind leftIntegerKind =
                    backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
                            function, instructionIndex, leftSlot, recursionDepth + 1u);
            EZrAotScalarLocalKind rightIntegerKind =
                    backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
                            function, instructionIndex, rightSlot, recursionDepth + 1u);
            TZrBool leftIsF64 = (TZrBool)(leftKind == ZR_AOT_SCALAR_LOCAL_KIND_F64);
            TZrBool rightIsF64 = (TZrBool)(rightKind == ZR_AOT_SCALAR_LOCAL_KIND_F64);
            TZrBool leftIsInteger = (TZrBool)(leftIntegerKind == ZR_AOT_SCALAR_LOCAL_KIND_I64 ||
                                              leftIntegerKind == ZR_AOT_SCALAR_LOCAL_KIND_U64);
            TZrBool rightIsInteger = (TZrBool)(rightIntegerKind == ZR_AOT_SCALAR_LOCAL_KIND_I64 ||
                                               rightIntegerKind == ZR_AOT_SCALAR_LOCAL_KIND_U64);

            kind = ((leftIsF64 && (rightIsF64 || rightIsInteger)) ||
                    (rightIsF64 && leftIsInteger))
                           ? ZR_AOT_SCALAR_LOCAL_KIND_F64
                           : ZR_AOT_SCALAR_LOCAL_KIND_NONE;
            continue;
        }

        if (opcode == ZR_INSTRUCTION_ENUM(NEG) && destinationSlot == slot) {
            TZrUInt32 sourceSlot = instruction->instruction.operand.operand1[0];
            EZrAotScalarLocalKind sourceKind = backend_aot_c_scalar_locals_f64_value_kind_before_instruction(
                    function, instructionIndex, sourceSlot, recursionDepth + 1u);

            kind = (sourceKind == ZR_AOT_SCALAR_LOCAL_KIND_F64)
                           ? ZR_AOT_SCALAR_LOCAL_KIND_F64
                           : ZR_AOT_SCALAR_LOCAL_KIND_NONE;
            continue;
        }

        if ((backend_aot_c_scalar_locals_kind_from_result_opcode(opcode) == ZR_AOT_SCALAR_LOCAL_KIND_F64 ||
             backend_aot_c_scalar_locals_kind_from_conversion_opcode(opcode) == ZR_AOT_SCALAR_LOCAL_KIND_F64) &&
            destinationSlot == slot) {
            kind = ZR_AOT_SCALAR_LOCAL_KIND_F64;
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot)) {
            kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;
        }
    }

    return kind;
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
        const SZrFunction *function,
        TZrUInt32 endInstructionIndex,
        TZrUInt32 slot,
        TZrUInt32 recursionDepth) {
    TZrUInt32 instructionIndex;
    EZrAotScalarLocalKind kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        recursionDepth > function->instructionsLength) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    for (instructionIndex = 0u;
         instructionIndex < endInstructionIndex && instructionIndex < function->instructionsLength;
         instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 destinationSlot = instruction->instruction.operandExtra;

        if (opcode == ZR_INSTRUCTION_OP_GET_CONSTANT && destinationSlot == slot) {
            kind = backend_aot_c_scalar_locals_kind_from_immediate_constant(
                    backend_aot_c_scalar_locals_get_constant_value(
                            function, instruction->instruction.operand.operand2[0]));
            if (kind != ZR_AOT_SCALAR_LOCAL_KIND_I64 && kind != ZR_AOT_SCALAR_LOCAL_KIND_U64) {
                kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;
            }
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_is_stack_copy(opcode) && destinationSlot == slot) {
            TZrInt32 sourceSlotSigned = instruction->instruction.operand.operand2[0];
            if (sourceSlotSigned < 0 || (TZrUInt32)sourceSlotSigned == slot) {
                kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;
                continue;
            }

            kind = backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
                    function,
                    instructionIndex,
                    (TZrUInt32)sourceSlotSigned,
                    recursionDepth + 1u);
            continue;
        }

        if ((opcode == ZR_INSTRUCTION_ENUM(ADD) ||
             opcode == ZR_INSTRUCTION_ENUM(SUB) ||
             opcode == ZR_INSTRUCTION_ENUM(MUL) ||
             opcode == ZR_INSTRUCTION_ENUM(DIV) ||
             opcode == ZR_INSTRUCTION_ENUM(MOD)) &&
            destinationSlot == slot) {
            TZrUInt32 leftSlot = instruction->instruction.operand.operand1[0];
            TZrUInt32 rightSlot = instruction->instruction.operand.operand1[1];
            EZrAotScalarLocalKind leftKind = backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
                    function, instructionIndex, leftSlot, recursionDepth + 1u);
            EZrAotScalarLocalKind rightKind = backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
                    function, instructionIndex, rightSlot, recursionDepth + 1u);

            if (leftKind == ZR_AOT_SCALAR_LOCAL_KIND_I64 &&
                rightKind == ZR_AOT_SCALAR_LOCAL_KIND_I64) {
                kind = ZR_AOT_SCALAR_LOCAL_KIND_I64;
            } else if (leftKind == ZR_AOT_SCALAR_LOCAL_KIND_U64 &&
                       rightKind == ZR_AOT_SCALAR_LOCAL_KIND_U64) {
                kind = ZR_AOT_SCALAR_LOCAL_KIND_U64;
            } else if ((leftKind == ZR_AOT_SCALAR_LOCAL_KIND_I64 &&
                        rightKind == ZR_AOT_SCALAR_LOCAL_KIND_U64) ||
                       (leftKind == ZR_AOT_SCALAR_LOCAL_KIND_U64 &&
                        rightKind == ZR_AOT_SCALAR_LOCAL_KIND_I64)) {
                kind = ZR_AOT_SCALAR_LOCAL_KIND_I64;
            } else {
                kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;
            }
            continue;
        }

        if (opcode == ZR_INSTRUCTION_ENUM(NEG) && destinationSlot == slot) {
            TZrUInt32 sourceSlot = instruction->instruction.operand.operand1[0];
            EZrAotScalarLocalKind sourceKind = backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
                    function, instructionIndex, sourceSlot, recursionDepth + 1u);

            kind = (sourceKind == ZR_AOT_SCALAR_LOCAL_KIND_I64 ||
                    sourceKind == ZR_AOT_SCALAR_LOCAL_KIND_U64)
                           ? ZR_AOT_SCALAR_LOCAL_KIND_I64
                           : ZR_AOT_SCALAR_LOCAL_KIND_NONE;
            continue;
        }

        if ((backend_aot_c_scalar_locals_kind_from_result_opcode(opcode) == ZR_AOT_SCALAR_LOCAL_KIND_I64 ||
             backend_aot_c_scalar_locals_kind_from_result_opcode(opcode) == ZR_AOT_SCALAR_LOCAL_KIND_U64 ||
             backend_aot_c_scalar_locals_kind_from_conversion_opcode(opcode) == ZR_AOT_SCALAR_LOCAL_KIND_I64 ||
             backend_aot_c_scalar_locals_kind_from_conversion_opcode(opcode) == ZR_AOT_SCALAR_LOCAL_KIND_U64) &&
            destinationSlot == slot) {
            EZrAotScalarLocalKind resultKind = backend_aot_c_scalar_locals_kind_from_result_opcode(opcode);
            kind = resultKind != ZR_AOT_SCALAR_LOCAL_KIND_NONE
                           ? resultKind
                           : backend_aot_c_scalar_locals_kind_from_conversion_opcode(opcode);
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot)) {
            kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;
        }
    }

    return kind;
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_i64_value_kind_before_instruction(
        const SZrFunction *function,
        TZrUInt32 endInstructionIndex,
        TZrUInt32 slot,
        TZrUInt32 recursionDepth) {
    EZrAotScalarLocalKind kind = backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
            function, endInstructionIndex, slot, recursionDepth);
    return kind == ZR_AOT_SCALAR_LOCAL_KIND_I64 ? kind : ZR_AOT_SCALAR_LOCAL_KIND_NONE;
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_u64_value_kind_before_instruction(
        const SZrFunction *function,
        TZrUInt32 endInstructionIndex,
        TZrUInt32 slot,
        TZrUInt32 recursionDepth) {
    EZrAotScalarLocalKind kind = backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
            function, endInstructionIndex, slot, recursionDepth);
    return kind == ZR_AOT_SCALAR_LOCAL_KIND_U64 ? kind : ZR_AOT_SCALAR_LOCAL_KIND_NONE;
}

static TZrBool backend_aot_c_scalar_locals_slot_is_generic_numeric_f64_binary_operand(
        const SZrFunction *function,
        TZrUInt32 firstInstructionIndex,
        TZrUInt32 slot,
        EZrAotScalarLocalKind slotKind) {
    TZrUInt32 instructionIndex;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        slotKind != ZR_AOT_SCALAR_LOCAL_KIND_F64) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 leftSlot;
        TZrUInt32 rightSlot;
        TZrUInt32 otherSlot;

        if (opcode != ZR_INSTRUCTION_ENUM(ADD) &&
            opcode != ZR_INSTRUCTION_ENUM(SUB) &&
            opcode != ZR_INSTRUCTION_ENUM(MUL) &&
            opcode != ZR_INSTRUCTION_ENUM(DIV) &&
            opcode != ZR_INSTRUCTION_ENUM(MOD)) {
            if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot)) {
                return ZR_FALSE;
            }
            continue;
        }

        leftSlot = instruction->instruction.operand.operand1[0];
        rightSlot = instruction->instruction.operand.operand1[1];
        if (leftSlot != slot && rightSlot != slot) {
            continue;
        }

        otherSlot = leftSlot == slot ? rightSlot : leftSlot;
        if (otherSlot == slot ||
            backend_aot_c_scalar_locals_constant_slot_kind_before_instruction(
                    function, instructionIndex, otherSlot) == ZR_AOT_SCALAR_LOCAL_KIND_F64 ||
            backend_aot_c_scalar_locals_stack_copy_source_constant_kind_before_instruction(
                    function, instructionIndex, otherSlot) == ZR_AOT_SCALAR_LOCAL_KIND_F64 ||
            backend_aot_c_scalar_locals_f64_value_kind_before_instruction(
                    function, instructionIndex, otherSlot, 0u) == ZR_AOT_SCALAR_LOCAL_KIND_F64) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_kind_has_float(EZrAotScalarLocalKind kind) {
    return (TZrBool)((kind & ZR_AOT_SCALAR_LOCAL_KIND_F64) != 0);
}

static TZrBool backend_aot_c_scalar_locals_kind_has_integer(EZrAotScalarLocalKind kind) {
    return (TZrBool)((kind & (ZR_AOT_SCALAR_LOCAL_KIND_I64 | ZR_AOT_SCALAR_LOCAL_KIND_U64)) != 0);
}

static TZrBool backend_aot_c_scalar_locals_kind_has_i64(EZrAotScalarLocalKind kind) {
    return (TZrBool)((kind & ZR_AOT_SCALAR_LOCAL_KIND_I64) != 0);
}

static TZrBool backend_aot_c_scalar_locals_kind_has_u64(EZrAotScalarLocalKind kind) {
    return (TZrBool)((kind & ZR_AOT_SCALAR_LOCAL_KIND_U64) != 0);
}

static TZrBool backend_aot_c_scalar_locals_kinds_form_mixed_f64_numeric(EZrAotScalarLocalKind leftKind,
                                                                        EZrAotScalarLocalKind rightKind) {
    return (TZrBool)((backend_aot_c_scalar_locals_kind_has_float(leftKind) &&
                      backend_aot_c_scalar_locals_kind_has_integer(rightKind)) ||
                     (backend_aot_c_scalar_locals_kind_has_float(rightKind) &&
                      backend_aot_c_scalar_locals_kind_has_integer(leftKind)));
}

static TZrBool backend_aot_c_scalar_locals_kinds_form_mixed_i64_u64_numeric(
        EZrAotScalarLocalKind leftKind,
        EZrAotScalarLocalKind rightKind) {
    return (TZrBool)((backend_aot_c_scalar_locals_kind_has_i64(leftKind) &&
                      backend_aot_c_scalar_locals_kind_has_u64(rightKind)) ||
                     (backend_aot_c_scalar_locals_kind_has_u64(leftKind) &&
                      backend_aot_c_scalar_locals_kind_has_i64(rightKind)));
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_generic_numeric_mixed_i64_u64_binary_opcode(
        EZrInstructionCode opcode) {
    return (TZrBool)(opcode == ZR_INSTRUCTION_ENUM(ADD) ||
                     opcode == ZR_INSTRUCTION_ENUM(SUB) ||
                     opcode == ZR_INSTRUCTION_ENUM(MUL) ||
                     opcode == ZR_INSTRUCTION_ENUM(DIV) ||
                     opcode == ZR_INSTRUCTION_ENUM(MOD) ||
                     opcode == ZR_INSTRUCTION_ENUM(ADD_UNSIGNED) ||
                     opcode == ZR_INSTRUCTION_ENUM(SUB_UNSIGNED) ||
                     opcode == ZR_INSTRUCTION_ENUM(MUL_UNSIGNED) ||
                     opcode == ZR_INSTRUCTION_ENUM(DIV_UNSIGNED) ||
                     opcode == ZR_INSTRUCTION_ENUM(MOD_UNSIGNED));
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_mixed_i64_u64_numeric_kind_before_instruction(
        const SZrFunction *function,
        TZrUInt32 instructionIndex,
        TZrUInt32 slot) {
    EZrAotScalarLocalKind kind = backend_aot_c_scalar_locals_constant_slot_kind_before_instruction(
            function, instructionIndex, slot);

    if (kind == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
        kind = backend_aot_c_scalar_locals_stack_copy_source_constant_kind_before_instruction(
                function, instructionIndex, slot);
    }
    if (kind == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
        kind = backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
                function, instructionIndex, slot, 0u);
    }
    return kind;
}

static TZrBool backend_aot_c_scalar_locals_slot_is_generic_numeric_mixed_i64_u64_binary_operand(
        const SZrFunction *function,
        TZrUInt32 firstInstructionIndex,
        TZrUInt32 slot,
        EZrAotScalarLocalKind slotKind) {
    TZrUInt32 instructionIndex;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        (!backend_aot_c_scalar_locals_kind_has_i64(slotKind) &&
         !backend_aot_c_scalar_locals_kind_has_u64(slotKind))) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 leftSlot;
        TZrUInt32 rightSlot;
        TZrUInt32 otherSlot;
        EZrAotScalarLocalKind otherKind;

        if (!backend_aot_c_scalar_locals_instruction_is_generic_numeric_mixed_i64_u64_binary_opcode(opcode)) {
            if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot)) {
                return ZR_FALSE;
            }
            continue;
        }

        leftSlot = instruction->instruction.operand.operand1[0];
        rightSlot = instruction->instruction.operand.operand1[1];
        if (leftSlot != slot && rightSlot != slot) {
            continue;
        }

        otherSlot = leftSlot == slot ? rightSlot : leftSlot;
        if (otherSlot == slot) {
            continue;
        }

        otherKind = backend_aot_c_scalar_locals_mixed_i64_u64_numeric_kind_before_instruction(
                function, instructionIndex, otherSlot);
        if (backend_aot_c_scalar_locals_kinds_form_mixed_i64_u64_numeric(slotKind, otherKind)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_generic_numeric_mixed_f64_binary_opcode(
        EZrInstructionCode opcode) {
    return (TZrBool)(opcode == ZR_INSTRUCTION_ENUM(ADD) ||
                     opcode == ZR_INSTRUCTION_ENUM(SUB) ||
                     opcode == ZR_INSTRUCTION_ENUM(MUL) ||
                     opcode == ZR_INSTRUCTION_ENUM(DIV) ||
                     opcode == ZR_INSTRUCTION_ENUM(MOD));
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_mixed_f64_numeric_kind_before_instruction(
        const SZrFunction *function,
        TZrUInt32 instructionIndex,
        TZrUInt32 slot) {
    EZrAotScalarLocalKind kind = backend_aot_c_scalar_locals_constant_slot_kind_before_instruction(
            function, instructionIndex, slot);

    if (kind == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
        kind = backend_aot_c_scalar_locals_stack_copy_source_constant_kind_before_instruction(
                function, instructionIndex, slot);
    }
    if (kind == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
        kind = backend_aot_c_scalar_locals_f64_value_kind_before_instruction(
                function, instructionIndex, slot, 0u);
    }
    return kind;
}

static TZrBool backend_aot_c_scalar_locals_slot_is_generic_numeric_mixed_f64_binary_operand(
        const SZrFunction *function,
        TZrUInt32 firstInstructionIndex,
        TZrUInt32 slot,
        EZrAotScalarLocalKind slotKind) {
    TZrUInt32 instructionIndex;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        (!backend_aot_c_scalar_locals_kind_has_float(slotKind) &&
         !backend_aot_c_scalar_locals_kind_has_integer(slotKind))) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 leftSlot;
        TZrUInt32 rightSlot;
        TZrUInt32 otherSlot;
        EZrAotScalarLocalKind otherKind;

        if (!backend_aot_c_scalar_locals_instruction_is_generic_numeric_mixed_f64_binary_opcode(opcode)) {
            if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot)) {
                return ZR_FALSE;
            }
            continue;
        }

        leftSlot = instruction->instruction.operand.operand1[0];
        rightSlot = instruction->instruction.operand.operand1[1];
        if (leftSlot != slot && rightSlot != slot) {
            continue;
        }

        otherSlot = leftSlot == slot ? rightSlot : leftSlot;
        if (otherSlot == slot) {
            continue;
        }

        otherKind = backend_aot_c_scalar_locals_mixed_f64_numeric_kind_before_instruction(
                function, instructionIndex, otherSlot);
        if (backend_aot_c_scalar_locals_kinds_form_mixed_f64_numeric(slotKind, otherKind)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_generic_numeric_i64_binary_opcode(EZrInstructionCode opcode) {
    return (TZrBool)(opcode == ZR_INSTRUCTION_ENUM(ADD) ||
                     opcode == ZR_INSTRUCTION_ENUM(SUB) ||
                     opcode == ZR_INSTRUCTION_ENUM(MUL) ||
                     opcode == ZR_INSTRUCTION_ENUM(DIV) ||
                     opcode == ZR_INSTRUCTION_ENUM(MOD));
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_generic_numeric_u64_binary_opcode(EZrInstructionCode opcode) {
    return (TZrBool)(opcode == ZR_INSTRUCTION_ENUM(ADD) ||
                     opcode == ZR_INSTRUCTION_ENUM(SUB) ||
                     opcode == ZR_INSTRUCTION_ENUM(MUL) ||
                     opcode == ZR_INSTRUCTION_ENUM(DIV) ||
                     opcode == ZR_INSTRUCTION_ENUM(MOD) ||
                     opcode == ZR_INSTRUCTION_ENUM(ADD_UNSIGNED) ||
                     opcode == ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_PLAIN_DEST) ||
                     opcode == ZR_INSTRUCTION_ENUM(SUB_UNSIGNED) ||
                     opcode == ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_PLAIN_DEST) ||
                     opcode == ZR_INSTRUCTION_ENUM(MUL_UNSIGNED) ||
                     opcode == ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_PLAIN_DEST) ||
                     opcode == ZR_INSTRUCTION_ENUM(DIV_UNSIGNED) ||
                     opcode == ZR_INSTRUCTION_ENUM(MOD_UNSIGNED));
}

static TZrBool backend_aot_c_scalar_locals_slot_is_generic_numeric_i64_binary_operand(
        const SZrFunction *function,
        TZrUInt32 firstInstructionIndex,
        TZrUInt32 slot,
        EZrAotScalarLocalKind slotKind) {
    TZrUInt32 instructionIndex;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        slotKind != ZR_AOT_SCALAR_LOCAL_KIND_I64) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 leftSlot;
        TZrUInt32 rightSlot;
        TZrUInt32 otherSlot;

        if (!backend_aot_c_scalar_locals_instruction_is_generic_numeric_i64_binary_opcode(opcode)) {
            if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot)) {
                return ZR_FALSE;
            }
            continue;
        }

        leftSlot = instruction->instruction.operand.operand1[0];
        rightSlot = instruction->instruction.operand.operand1[1];
        if (leftSlot != slot && rightSlot != slot) {
            continue;
        }

        otherSlot = leftSlot == slot ? rightSlot : leftSlot;
        if (otherSlot == slot ||
            backend_aot_c_scalar_locals_constant_slot_kind_before_instruction(
                    function, instructionIndex, otherSlot) == ZR_AOT_SCALAR_LOCAL_KIND_I64 ||
            backend_aot_c_scalar_locals_stack_copy_source_constant_kind_before_instruction(
                    function, instructionIndex, otherSlot) == ZR_AOT_SCALAR_LOCAL_KIND_I64 ||
            backend_aot_c_scalar_locals_i64_value_kind_before_instruction(
                    function, instructionIndex, otherSlot, 0u) == ZR_AOT_SCALAR_LOCAL_KIND_I64) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_slot_is_generic_numeric_u64_binary_operand(
        const SZrFunction *function,
        TZrUInt32 firstInstructionIndex,
        TZrUInt32 slot,
        EZrAotScalarLocalKind slotKind) {
    TZrUInt32 instructionIndex;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        slotKind != ZR_AOT_SCALAR_LOCAL_KIND_U64) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 leftSlot;
        TZrUInt32 rightSlot;
        TZrUInt32 otherSlot;

        if (!backend_aot_c_scalar_locals_instruction_is_generic_numeric_u64_binary_opcode(opcode)) {
            if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot)) {
                return ZR_FALSE;
            }
            continue;
        }

        leftSlot = instruction->instruction.operand.operand1[0];
        rightSlot = instruction->instruction.operand.operand1[1];
        if (leftSlot != slot && rightSlot != slot) {
            continue;
        }

        otherSlot = leftSlot == slot ? rightSlot : leftSlot;
        if (otherSlot == slot ||
            backend_aot_c_scalar_locals_constant_slot_kind_before_instruction(
                    function, instructionIndex, otherSlot) == ZR_AOT_SCALAR_LOCAL_KIND_U64 ||
            backend_aot_c_scalar_locals_stack_copy_source_constant_kind_before_instruction(
                    function, instructionIndex, otherSlot) == ZR_AOT_SCALAR_LOCAL_KIND_U64 ||
            backend_aot_c_scalar_locals_u64_value_kind_before_instruction(
                    function, instructionIndex, otherSlot, 0u) == ZR_AOT_SCALAR_LOCAL_KIND_U64) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_slot_is_generic_numeric_i64_unary_operand(
        const SZrFunction *function,
        TZrUInt32 firstInstructionIndex,
        TZrUInt32 slot,
        EZrAotScalarLocalKind slotKind) {
    TZrUInt32 instructionIndex;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        slotKind != ZR_AOT_SCALAR_LOCAL_KIND_I64) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if (opcode != ZR_INSTRUCTION_ENUM(NEG)) {
            if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot)) {
                return ZR_FALSE;
            }
            continue;
        }

        if (instruction->instruction.operand.operand1[0] == slot) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_slot_is_generic_numeric_u64_neg_to_i64_operand(
        const SZrFunction *function,
        TZrUInt32 firstInstructionIndex,
        TZrUInt32 slot,
        EZrAotScalarLocalKind slotKind) {
    TZrUInt32 instructionIndex;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        slotKind != ZR_AOT_SCALAR_LOCAL_KIND_U64) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if (opcode != ZR_INSTRUCTION_ENUM(NEG)) {
            if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot)) {
                return ZR_FALSE;
            }
            continue;
        }

        if (instruction->instruction.operand.operand1[0] == slot) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_slot_is_power_operand(const SZrFunction *function,
                                                                 TZrUInt32 slot) {
    TZrUInt32 instructionIndex;

    if (function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return ZR_FALSE;
    }

    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if (backend_aot_c_scalar_locals_kind_from_power_opcode(opcode) == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
            continue;
        }

        if (instruction->instruction.operand.operand1[0] == slot ||
            instruction->instruction.operand.operand1[1] == slot) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* A later definition cannot consume the value currently being classified. */
static TZrBool backend_aot_c_scalar_locals_instruction_redefines_slot(const TZrInstruction *instruction,
                                                                    TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }
    if (backend_aot_c_scalar_locals_instruction_resets_slot(instruction, slot)) {
        return ZR_TRUE;
    }
    if (instruction->instruction.operandExtra != slot) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    return (TZrBool)(opcode == ZR_INSTRUCTION_ENUM(GET_STACK) ||
                     opcode == ZR_INSTRUCTION_ENUM(SET_STACK) ||
                     opcode == ZR_INSTRUCTION_ENUM(GET_CONSTANT) ||
                     opcode == ZR_INSTRUCTION_ENUM(GET_BY_INDEX) ||
                     opcode == ZR_INSTRUCTION_ENUM(GET_MEMBER) ||
                     backend_aot_c_scalar_locals_instruction_is_call_result_write(opcode) ||
                     backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot));
}

static TZrBool backend_aot_c_scalar_locals_slot_has_later_scalar_consumer(const SZrFunction *function,
                                                                          TZrUInt32 firstInstructionIndex,
                                                                          TZrUInt32 slot) {
    TZrUInt32 instructionIndex;

    if (function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if ((opcode == ZR_INSTRUCTION_ENUM(JUMP_IF) || opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE)) &&
            instruction->instruction.operandExtra == slot) {
            return ZR_TRUE;
        }

        if (!backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(instruction, slot)) {
            if (backend_aot_c_scalar_locals_instruction_redefines_slot(instruction, slot)) {
                break;
            }
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_reads_call_argument_slot(instruction, slot) ||
            backend_aot_c_scalar_locals_kind_from_result_opcode(opcode) != ZR_AOT_SCALAR_LOCAL_KIND_NONE ||
            backend_aot_c_scalar_locals_kind_from_conversion_opcode(opcode) != ZR_AOT_SCALAR_LOCAL_KIND_NONE ||
            backend_aot_c_scalar_locals_kind_from_power_opcode(opcode) != ZR_AOT_SCALAR_LOCAL_KIND_NONE ||
            backend_aot_c_scalar_locals_instruction_is_stack_copy(opcode) ||
            opcode == ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL) ||
            opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL) ||
            opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT) ||
            opcode == ZR_INSTRUCTION_ENUM(NEG) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST) ||
            opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST) ||
            opcode == ZR_INSTRUCTION_OP_FUNCTION_RETURN) {
            return ZR_TRUE;
        }
        if (backend_aot_c_scalar_locals_instruction_redefines_slot(instruction, slot)) {
            break;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_slot_is_later_materialized_signed_constant(
        const SZrFunction *function,
        TZrUInt32 firstInstructionIndex,
        TZrUInt32 slot,
        TZrInt32 constantIndex) {
    TZrUInt32 instructionIndex;

    if (function == ZR_NULL || function->instructionsList == ZR_NULL || constantIndex < 0) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if ((TZrInt32)instruction->instruction.operand.operand1[1] != constantIndex) {
            continue;
        }

        switch (opcode) {
            case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_CONST:
            case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_CONST:
            case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_CONST:
            case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_CONST:
            case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_CONST:
            case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_CONST:
            case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_STACK_CONST:
            case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK_CONST:
            case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_STACK_CONST:
            case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_STACK_CONST:
                if (instruction->instruction.operand.operand0[1] == slot) {
                    return ZR_TRUE;
                }
                break;

            case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_LOAD_CONST:
                if (instruction->instruction.operand.operand0[2] == slot) {
                    return ZR_TRUE;
                }
                break;

            default:
                break;
        }
    }

    return ZR_FALSE;
}

static void backend_aot_c_scalar_locals_record_conversion_destinations(EZrAotScalarLocalKind *slotKinds,
                                                                       TZrUInt32 slotCount,
                                                                       const SZrFunction *function) {
    TZrUInt32 instructionIndex;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return;
    }

    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        EZrAotScalarLocalKind kind = backend_aot_c_scalar_locals_kind_from_conversion_opcode(opcode);
        backend_aot_c_scalar_locals_record_slot(slotKinds, slotCount, instruction->instruction.operandExtra, kind);
    }
}

static void backend_aot_c_scalar_locals_record_immediate_constant_destinations(EZrAotScalarLocalKind *slotKinds,
                                                                               TZrUInt32 slotCount,
                                                                               const SZrFunction *function) {
    TZrUInt32 instructionIndex;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return;
    }

    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        const SZrTypeValue *constantValue;
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        EZrAotScalarLocalKind constantKind;

        if (opcode != ZR_INSTRUCTION_OP_GET_CONSTANT) {
            continue;
        }

        constantValue = backend_aot_c_scalar_locals_get_constant_value(
                function, instruction->instruction.operand.operand2[0]);
        constantKind = backend_aot_c_scalar_locals_kind_from_immediate_constant(constantValue);
        if (!backend_aot_c_scalar_locals_slot_is_power_operand(function, instruction->instruction.operandExtra) &&
            !backend_aot_c_scalar_locals_slot_is_generic_numeric_f64_binary_operand(
                    function,
                    instructionIndex + 1u,
                    instruction->instruction.operandExtra,
                    constantKind) &&
            !backend_aot_c_scalar_locals_slot_is_generic_numeric_mixed_f64_binary_operand(
                    function,
                    instructionIndex + 1u,
                    instruction->instruction.operandExtra,
                    constantKind) &&
            !backend_aot_c_scalar_locals_slot_is_generic_numeric_mixed_i64_u64_binary_operand(
                    function,
                    instructionIndex + 1u,
                    instruction->instruction.operandExtra,
                    constantKind) &&
            !backend_aot_c_scalar_locals_slot_is_generic_numeric_i64_binary_operand(
                    function,
                    instructionIndex + 1u,
                    instruction->instruction.operandExtra,
                    constantKind) &&
            !backend_aot_c_scalar_locals_slot_is_generic_numeric_u64_binary_operand(
                    function,
                    instructionIndex + 1u,
                    instruction->instruction.operandExtra,
                    constantKind) &&
            !backend_aot_c_scalar_locals_slot_is_generic_numeric_i64_unary_operand(
                    function,
                    instructionIndex + 1u,
                    instruction->instruction.operandExtra,
                    constantKind) &&
            !backend_aot_c_scalar_locals_slot_is_generic_numeric_u64_neg_to_i64_operand(
                    function,
                    instructionIndex + 1u,
                    instruction->instruction.operandExtra,
                    constantKind) &&
            !backend_aot_c_scalar_locals_slot_has_later_scalar_consumer(function,
                                                                        instructionIndex + 1u,
                                                                        instruction->instruction.operandExtra) &&
            !backend_aot_c_scalar_locals_slot_is_later_materialized_signed_constant(
                    function,
                    instructionIndex + 1u,
                    instruction->instruction.operandExtra,
                    instruction->instruction.operand.operand2[0])) {
            continue;
        }

        backend_aot_c_scalar_locals_record_slot(slotKinds,
                                                slotCount,
                                                instruction->instruction.operandExtra,
                                                constantKind);
    }
}

static void backend_aot_c_scalar_locals_record_power_destinations(EZrAotScalarLocalKind *slotKinds,
                                                                  TZrUInt32 slotCount,
                                                                  const SZrFunction *function) {
    TZrUInt32 instructionIndex;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return;
    }

    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        EZrAotScalarLocalKind kind = backend_aot_c_scalar_locals_kind_from_power_opcode(opcode);
        backend_aot_c_scalar_locals_record_slot(slotKinds, slotCount, instruction->instruction.operandExtra, kind);
    }
}

static void backend_aot_c_scalar_locals_record_generic_numeric_destinations(EZrAotScalarLocalKind *slotKinds,
                                                                            TZrUInt32 slotCount,
                                                                            const SZrFunction *function) {
    TZrUInt32 instructionIndex;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return;
    }

    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 destinationSlot;
        TZrUInt32 leftSlot;
        TZrUInt32 rightSlot;

        if (opcode != ZR_INSTRUCTION_ENUM(ADD) &&
            opcode != ZR_INSTRUCTION_ENUM(SUB) &&
            opcode != ZR_INSTRUCTION_ENUM(MUL) &&
            opcode != ZR_INSTRUCTION_ENUM(DIV) &&
            opcode != ZR_INSTRUCTION_ENUM(MOD) &&
            opcode != ZR_INSTRUCTION_ENUM(NEG)) {
            continue;
        }

        destinationSlot = instruction->instruction.operandExtra;
        if (opcode == ZR_INSTRUCTION_ENUM(NEG)) {
            TZrUInt32 sourceSlot = instruction->instruction.operand.operand1[0];
            if (destinationSlot >= slotCount || sourceSlot >= slotCount) {
                continue;
            }
            if ((slotKinds[sourceSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) != 0) {
                backend_aot_c_scalar_locals_record_slot(
                        slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_F64);
            }
            if ((slotKinds[sourceSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) != 0) {
                backend_aot_c_scalar_locals_record_slot(
                        slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_I64);
            }
            if ((slotKinds[sourceSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) != 0) {
                backend_aot_c_scalar_locals_record_slot(
                        slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_I64);
            }
            continue;
        }

        leftSlot = instruction->instruction.operand.operand1[0];
        rightSlot = instruction->instruction.operand.operand1[1];
        if (destinationSlot >= slotCount || leftSlot >= slotCount || rightSlot >= slotCount) {
            continue;
        }

        if ((slotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) != 0 &&
            (slotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) != 0) {
            backend_aot_c_scalar_locals_record_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_F64);
        }
        if (backend_aot_c_scalar_locals_instruction_is_generic_numeric_mixed_f64_binary_opcode(opcode) &&
            backend_aot_c_scalar_locals_kinds_form_mixed_f64_numeric(slotKinds[leftSlot], slotKinds[rightSlot])) {
            backend_aot_c_scalar_locals_record_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_F64);
        }
        if (backend_aot_c_scalar_locals_instruction_is_generic_numeric_mixed_i64_u64_binary_opcode(opcode) &&
            backend_aot_c_scalar_locals_kinds_form_mixed_i64_u64_numeric(slotKinds[leftSlot], slotKinds[rightSlot])) {
            backend_aot_c_scalar_locals_record_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_I64);
        }
        if (backend_aot_c_scalar_locals_instruction_is_generic_numeric_i64_binary_opcode(opcode) &&
            (slotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) != 0 &&
            (slotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) != 0) {
            backend_aot_c_scalar_locals_record_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_I64);
        }
        if (backend_aot_c_scalar_locals_instruction_is_generic_numeric_u64_binary_opcode(opcode) &&
            (slotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) != 0 &&
            (slotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) != 0) {
            backend_aot_c_scalar_locals_record_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_U64);
        }
    }
}

static void backend_aot_c_scalar_locals_record_result_destinations(EZrAotScalarLocalKind *slotKinds,
                                                                   TZrUInt32 slotCount,
                                                                   const SZrFunction *function) {
    TZrUInt32 instructionIndex;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return;
    }

    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        EZrAotScalarLocalKind kind = backend_aot_c_scalar_locals_kind_from_result_opcode(opcode);
        backend_aot_c_scalar_locals_record_slot(slotKinds, slotCount, instruction->instruction.operandExtra, kind);
    }
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_stack_copy_destination_consumers(
        const SZrFunction *function,
        const EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        TZrUInt32 stackCopyInstructionIndex,
        TZrUInt32 destinationSlot,
        EZrAotScalarLocalKind candidateKind,
        TZrUInt32 recursionDepth) {
    TZrUInt32 instructionIndex;
    EZrAotScalarLocalKind kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        slotKinds == ZR_NULL ||
        destinationSlot >= slotCount ||
        stackCopyInstructionIndex >= function->instructionsLength ||
        recursionDepth > function->instructionsLength) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    for (instructionIndex = stackCopyInstructionIndex + 1u;
         instructionIndex < function->instructionsLength;
         instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        EZrAotScalarLocalKind consumerKind;

        if (opcode == ZR_INSTRUCTION_ENUM(JUMP_IF) &&
            instruction->instruction.operandExtra == destinationSlot) {
            kind = (EZrAotScalarLocalKind)(
                    kind | backend_aot_c_scalar_locals_truthiness_consumer_kind(candidateKind));
            continue;
        }

        if (opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT) &&
            instruction->instruction.operand.operand1[0] == destinationSlot) {
            kind = (EZrAotScalarLocalKind)(
                    kind | backend_aot_c_scalar_locals_truthiness_consumer_kind(candidateKind));
            continue;
        }

        if (opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE) &&
            instruction->instruction.operandExtra == destinationSlot) {
            kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
            continue;
        }

        if (opcode == ZR_INSTRUCTION_OP_FUNCTION_RETURN &&
            instruction->instruction.operand.operand1[0] == destinationSlot) {
            kind = (EZrAotScalarLocalKind)(kind | candidateKind);
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_is_stack_copy(opcode) &&
            instruction->instruction.operand.operand2[0] == (TZrInt32)destinationSlot &&
            instruction->instruction.operandExtra < slotCount) {
            TZrUInt32 nextDestinationSlot = instruction->instruction.operandExtra;
            consumerKind = backend_aot_c_scalar_locals_semir_kind_for_exec_destination(
                    function, instructionIndex, nextDestinationSlot);
            if (consumerKind == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
                consumerKind = backend_aot_c_scalar_locals_kind_from_stack_copy_destination_consumers(
                        function,
                        slotKinds,
                        slotCount,
                        instructionIndex,
                        nextDestinationSlot,
                        candidateKind,
                        recursionDepth + 1u);
            }
            kind = (EZrAotScalarLocalKind)(kind | consumerKind);
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(instruction, destinationSlot)) {
            consumerKind = backend_aot_c_scalar_locals_stack_copy_operand_consumer_kind(
                    instruction, destinationSlot, candidateKind, slotKinds, slotCount);
            kind = (EZrAotScalarLocalKind)(kind | consumerKind);
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_replaces_call_result_slot(instruction, destinationSlot)) {
            break;
        }
    }

    return kind;
}

static void backend_aot_c_scalar_locals_record_stack_copy_destinations(EZrAotScalarLocalKind *slotKinds,
                                                                       TZrUInt32 slotCount,
                                                                       const SZrFunction *function) {
    TZrUInt32 instructionIndex;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return;
    }

    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrInt32 sourceSlotSigned = instruction->instruction.operand.operand2[0];
        TZrUInt32 sourceSlot;
        TZrUInt32 destinationSlot;
        EZrAotScalarLocalKind sourceKind;
        EZrAotScalarLocalKind consumerKind;
        EZrAotScalarLocalKind narrowedKind;

        if (!backend_aot_c_scalar_locals_instruction_is_stack_copy(opcode) || sourceSlotSigned < 0) {
            continue;
        }

        sourceSlot = (TZrUInt32)sourceSlotSigned;
        destinationSlot = instruction->instruction.operandExtra;
        if (sourceSlot >= slotCount || destinationSlot >= slotCount) {
            continue;
        }

        sourceKind = backend_aot_c_scalar_locals_semir_kind_for_exec_destination(
                function, instructionIndex, destinationSlot);
        if (sourceKind == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
            sourceKind = slotKinds[sourceSlot];
        }
        if (sourceKind == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
            sourceKind = backend_aot_c_scalar_locals_integer_value_kind_before_instruction(
                    function, instructionIndex, sourceSlot, 0u);
        }
        if (sourceKind == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
            sourceKind = backend_aot_c_scalar_locals_f64_value_kind_before_instruction(
                    function, instructionIndex, sourceSlot, 0u);
        }
        consumerKind = backend_aot_c_scalar_locals_kind_from_stack_copy_destination_consumers(
                function, slotKinds, slotCount, instructionIndex, destinationSlot, sourceKind, 0u);
        if (consumerKind != ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
            narrowedKind = (EZrAotScalarLocalKind)(sourceKind & consumerKind);
            sourceKind = narrowedKind != ZR_AOT_SCALAR_LOCAL_KIND_NONE ? narrowedKind : consumerKind;
        }
        backend_aot_c_scalar_locals_record_slot(slotKinds, slotCount, destinationSlot, sourceKind);
        if (sourceKind == ZR_AOT_SCALAR_LOCAL_KIND_NONE &&
            backend_aot_c_scalar_locals_slot_is_call_result_destination(function, sourceSlot)) {
            backend_aot_c_scalar_locals_record_slot(
                    slotKinds, slotCount, sourceSlot, slotKinds[destinationSlot]);
        }
    }
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_call_result_consumers(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const SZrFunction *function,
        TZrUInt32 callInstructionIndex,
        TZrUInt32 destinationSlot) {
    TZrUInt32 instructionIndex;
    EZrAotScalarLocalKind kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    EZrAotScalarLocalKind calleeKind;

    if (slotKinds == ZR_NULL ||
        function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        callInstructionIndex >= function->instructionsLength) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    calleeKind = backend_aot_c_scalar_locals_kind_from_call_result_callee(
            function, callInstructionIndex);

    for (instructionIndex = callInstructionIndex + 1u;
         instructionIndex < function->instructionsLength;
         instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if (opcode == ZR_INSTRUCTION_ENUM(JUMP_IF) &&
            instruction->instruction.operandExtra == destinationSlot) {
            EZrAotScalarLocalKind candidateKind = destinationSlot < slotCount
                                                          ? slotKinds[destinationSlot]
                                                          : ZR_AOT_SCALAR_LOCAL_KIND_NONE;
            if (candidateKind == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
                candidateKind = calleeKind;
            }
            kind = (EZrAotScalarLocalKind)(
                    kind | backend_aot_c_scalar_locals_truthiness_consumer_kind(candidateKind));
            continue;
        }

        if (opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE) &&
            instruction->instruction.operandExtra == destinationSlot) {
            kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
            continue;
        }

        if (opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT) &&
            instruction->instruction.operand.operand1[0] == destinationSlot) {
            EZrAotScalarLocalKind candidateKind = calleeKind;
            if (candidateKind == ZR_AOT_SCALAR_LOCAL_KIND_NONE && destinationSlot < slotCount) {
                candidateKind = slotKinds[destinationSlot];
            }
            kind = (EZrAotScalarLocalKind)(kind | candidateKind);
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_is_stack_copy(opcode) &&
            instruction->instruction.operand.operand2[0] == (TZrInt32)destinationSlot &&
            instruction->instruction.operandExtra < slotCount) {
            EZrAotScalarLocalKind candidateKind = calleeKind;
            EZrAotScalarLocalKind copyConsumerKind;
            TZrUInt32 copyDestinationSlot = instruction->instruction.operandExtra;

            if (candidateKind == ZR_AOT_SCALAR_LOCAL_KIND_NONE && destinationSlot < slotCount) {
                candidateKind = slotKinds[destinationSlot];
            }
            copyConsumerKind =
                    backend_aot_c_scalar_locals_semir_kind_for_exec_destination(
                            function, instructionIndex, copyDestinationSlot);
            if (copyConsumerKind == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
                copyConsumerKind =
                        backend_aot_c_scalar_locals_kind_from_stack_copy_destination_consumers(
                                function,
                                slotKinds,
                                slotCount,
                                instructionIndex,
                                copyDestinationSlot,
                                candidateKind,
                                0u);
            }
            kind = (EZrAotScalarLocalKind)(kind | copyConsumerKind);
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_replaces_call_result_slot(instruction, destinationSlot)) {
            break;
        }
    }

    return kind;
}

static void backend_aot_c_scalar_locals_record_call_result_destinations(EZrAotScalarLocalKind *slotKinds,
                                                                        TZrUInt32 slotCount,
                                                                        const SZrFunction *function) {
    TZrUInt32 instructionIndex;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return;
    }

    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 destinationSlot;
        EZrAotScalarLocalKind kind;
        EZrAotScalarLocalKind calleeKind;

        if (!backend_aot_c_scalar_locals_instruction_is_call_result_write(opcode)) {
            continue;
        }

        destinationSlot = instruction->instruction.operandExtra;
        if (backend_aot_c_scalar_call_result_has_nonprimitive_type(
                    function,
                    scalar_call_result_callee(function, instructionIndex),
                    instructionIndex,
                    destinationSlot)) {
            continue;
        }
        calleeKind = backend_aot_c_scalar_locals_kind_from_call_result_callee(
                function, instructionIndex);
        if (calleeKind != ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
            kind = calleeKind;
        } else {
            kind = backend_aot_c_scalar_locals_semir_kind_for_exec_destination(
                    function, instructionIndex, destinationSlot);
        }
        if (kind == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
            kind = backend_aot_c_scalar_locals_kind_from_call_result_consumers(
                    slotKinds, slotCount, function, instructionIndex, destinationSlot);
        }
        if (kind == ZR_AOT_SCALAR_LOCAL_KIND_NONE &&
            destinationSlot < slotCount) {
            kind = slotKinds[destinationSlot];
        }

        backend_aot_c_scalar_locals_record_slot(slotKinds, slotCount, destinationSlot, kind);
    }
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_generic_logical_not_destination_consumers(
        const SZrFunction *function,
        TZrUInt32 slotCount,
        TZrUInt32 logicalNotInstructionIndex,
        TZrUInt32 destinationSlot,
        TZrUInt32 recursionDepth) {
    TZrUInt32 instructionIndex;
    EZrAotScalarLocalKind kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;

    if (function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        destinationSlot >= slotCount ||
        logicalNotInstructionIndex >= function->instructionsLength ||
        recursionDepth > function->instructionsLength) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    for (instructionIndex = logicalNotInstructionIndex + 1u;
         instructionIndex < function->instructionsLength;
         instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if ((opcode == ZR_INSTRUCTION_ENUM(JUMP_IF) || opcode == ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE)) &&
            instruction->instruction.operandExtra == destinationSlot) {
            kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
            continue;
        }

        if (backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(instruction, destinationSlot)) {
            break;
        }

        if (backend_aot_c_scalar_locals_instruction_replaces_call_result_slot(instruction, destinationSlot)) {
            break;
        }
    }

    return (EZrAotScalarLocalKind)(kind & ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
}

static void backend_aot_c_scalar_locals_record_generic_logical_not_destinations(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const SZrFunction *function) {
    TZrUInt32 instructionIndex;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return;
    }

    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 destinationSlot;
        EZrAotScalarLocalKind consumerKind;

        if (opcode != ZR_INSTRUCTION_ENUM(LOGICAL_NOT)) {
            continue;
        }

        destinationSlot = instruction->instruction.operandExtra;
        if (destinationSlot >= slotCount) {
            continue;
        }

        consumerKind = backend_aot_c_scalar_locals_kind_from_generic_logical_not_destination_consumers(
                function, slotCount, instructionIndex, destinationSlot, 0u);
        backend_aot_c_scalar_locals_record_slot(
                slotKinds,
                slotCount,
                destinationSlot,
                (EZrAotScalarLocalKind)(consumerKind & ZR_AOT_SCALAR_LOCAL_KIND_BOOL));
    }
}

static void backend_aot_c_scalar_locals_record_generic_bool_compare_destinations(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const SZrFunction *function) {
    TZrUInt32 instructionIndex;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return;
    }

    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 destinationSlot;
        TZrUInt32 leftSlot;
        TZrUInt32 rightSlot;
        TZrBool hasBoolOperands;
        TZrBool hasI64Operands;
        TZrBool hasU64Operands;
        TZrBool hasF64Operands;
        TZrBool hasMixedPrimitiveOperands;
        EZrAotScalarLocalKind leftPrimitiveKind;
        EZrAotScalarLocalKind rightPrimitiveKind;
        EZrAotScalarLocalKind consumerKind;

        if (opcode != ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL) &&
            opcode != ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL)) {
            continue;
        }

        destinationSlot = instruction->instruction.operandExtra;
        leftSlot = instruction->instruction.operand.operand1[0];
        rightSlot = instruction->instruction.operand.operand1[1];
        if (destinationSlot >= slotCount ||
            leftSlot >= slotCount ||
            rightSlot >= slotCount) {
            continue;
        }

        hasBoolOperands = (TZrBool)((slotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_BOOL) != 0 &&
                                    (slotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_BOOL) != 0);
        hasI64Operands = (TZrBool)((slotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) != 0 &&
                                   (slotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) != 0);
        hasU64Operands = (TZrBool)((slotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) != 0 &&
                                   (slotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) != 0);
        hasF64Operands = (TZrBool)((slotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) != 0 &&
                                   (slotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) != 0);
        leftPrimitiveKind = backend_aot_c_scalar_locals_single_primitive_kind(slotKinds[leftSlot]);
        rightPrimitiveKind = backend_aot_c_scalar_locals_single_primitive_kind(slotKinds[rightSlot]);
        hasMixedPrimitiveOperands = (TZrBool)(
                backend_aot_c_scalar_locals_kind_is_single_primitive(leftPrimitiveKind) &&
                backend_aot_c_scalar_locals_kind_is_single_primitive(rightPrimitiveKind) &&
                leftPrimitiveKind != rightPrimitiveKind);
        if (!hasBoolOperands && !hasI64Operands && !hasU64Operands && !hasF64Operands &&
            !hasMixedPrimitiveOperands) {
            continue;
        }

        consumerKind = backend_aot_c_scalar_locals_kind_from_generic_logical_not_destination_consumers(
                function, slotCount, instructionIndex, destinationSlot, 0u);
        backend_aot_c_scalar_locals_record_slot(
                slotKinds,
                slotCount,
                destinationSlot,
                (EZrAotScalarLocalKind)(consumerKind & ZR_AOT_SCALAR_LOCAL_KIND_BOOL));
    }
}

/* A child closure binds a captured parent slot to the live frame value, so a
 * call can change it without any write in this function. Such a slot has no
 * scalar C local: every read and write goes through the value slot. Captures by
 * deeper functions pass through a direct child, which lists them too. */
static void backend_aot_c_scalar_locals_clear_captured_slots(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const SZrFunction *function) {
    if (slotKinds == ZR_NULL || function == ZR_NULL ||
        function->childFunctionList == ZR_NULL) {
        return;
    }

    for (TZrUInt32 childIndex = 0u; childIndex < function->childFunctionLength; childIndex++) {
        const SZrFunction *child = &function->childFunctionList[childIndex];

        if (child->closureValueList == ZR_NULL) {
            continue;
        }
        for (TZrUInt32 index = 0u; index < child->closureValueLength; index++) {
            const SZrFunctionClosureVariable *capture = &child->closureValueList[index];

            if (capture->inStack) {
                backend_aot_c_scalar_locals_set_slot(
                        slotKinds, slotCount, capture->index, ZR_AOT_SCALAR_LOCAL_KIND_NONE);
            }
        }
    }
}

/* A callee writes a slot through a reference to it, so a C copy of that slot would go stale. */
static void backend_aot_c_scalar_locals_clear_referenced_slots(EZrAotScalarLocalKind *slotKinds,
                                                               TZrUInt32 slotCount,
                                                               const SZrFunction *function) {
    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL) {
        return;
    }
    /* The slot of a `ref` parameter holds the reference, not a value of the declared type. */
    for (TZrUInt32 index = 0u; index < function->typedLocalBindingLength; index++) {
        const SZrFunctionTypedLocalBinding *binding = &function->typedLocalBindings[index];

        if (backend_aot_c_scalar_stack_copy_binding_holds_reference(binding)) {
            backend_aot_c_scalar_locals_set_slot(
                    slotKinds, slotCount, binding->stackSlot, ZR_AOT_SCALAR_LOCAL_KIND_NONE);
        }
    }
    for (TZrUInt32 index = 0u; index < function->instructionsLength; index++) {
        const TZrInstruction *instruction = &function->instructionsList[index];

        if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_LOCAL)) {
            backend_aot_c_scalar_locals_set_slot(slotKinds,
                                                 slotCount,
                                                 (TZrUInt32)instruction->instruction.operand.operand2[0],
                                                 ZR_AOT_SCALAR_LOCAL_KIND_NONE);
        }
    }
}

/* Answers that depend on the function alone. The queries below ask for them once per instruction and slot. */
struct SZrAotScalarLocalFacts {
    TZrBool hasSlotCount;
    TZrUInt32 slotCount;
    EZrAotScalarLocalKind *declaredKinds;
    /* Kinds at the start of every block, by the boolValueOnly argument: block index * slotCount + slot. */
    EZrAotScalarLocalKind *blockEntryKinds[2];
    /* The SemIR records of an instruction, in list order. Both hold a record index + 1, and 0 ends a chain. */
    TZrUInt32 *firstSemIrOfInstruction;
    TZrUInt32 *nextSemIrOfRecord;
};

struct SZrAotScalarLocalFacts *backend_aot_c_scalar_locals_facts_new(void) {
    return (struct SZrAotScalarLocalFacts *)calloc(1u, sizeof(struct SZrAotScalarLocalFacts));
}

void backend_aot_c_scalar_locals_facts_free(struct SZrAotScalarLocalFacts *facts) {
    if (facts != ZR_NULL) {
        free(facts->declaredKinds);
        free(facts->blockEntryKinds[0]);
        free(facts->blockEntryKinds[1]);
        free(facts->firstSemIrOfInstruction);
        free(facts->nextSemIrOfRecord);
        free(facts);
    }
}

static void backend_aot_c_scalar_locals_compute_declared_kinds(EZrAotScalarLocalKind *slotKinds,
                                                               TZrUInt32 slotCount,
                                                               const SZrAotExecIrFunction *functionIr) {
    const SZrFunction *function = functionIr->function;
    /* ExecIR has no edges from a faulting instruction to catch or finally. A
     * handler would read a frame slot whose write a scalar local made redundant,
     * so a function with handlers keeps every value in its frame slot. */
    if (functionIr->genericDivisionMayReturnNull || (function != ZR_NULL && function->exceptionHandlerCount > 0)) {
        return;
    }
    backend_aot_c_scalar_locals_record_typed_locals(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_record_semir(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_record_immediate_constant_destinations(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_record_conversion_destinations(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_record_power_destinations(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_record_result_destinations(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_record_call_result_destinations(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_record_stack_copy_destinations(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_record_generic_numeric_destinations(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_record_generic_logical_not_destinations(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_record_generic_bool_compare_destinations(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_clear_captured_slots(slotKinds, slotCount, function);
    backend_aot_c_scalar_locals_clear_referenced_slots(slotKinds, slotCount, function);
}

/* slotKinds holds zeros and slotCount is the slot count of the function. */
static void backend_aot_c_scalar_locals_record_all(EZrAotScalarLocalKind *slotKinds,
                                                   TZrUInt32 slotCount,
                                                   const SZrAotExecIrFunction *functionIr) {
    struct SZrAotScalarLocalFacts *facts = functionIr->scalarLocalFacts;

    if (facts != ZR_NULL && facts->declaredKinds != ZR_NULL) {
        memcpy(slotKinds, facts->declaredKinds, (size_t)slotCount * sizeof(*slotKinds));
        return;
    }
    backend_aot_c_scalar_locals_compute_declared_kinds(slotKinds, slotCount, functionIr);
    if (facts != ZR_NULL && slotCount != 0u) {
        facts->declaredKinds = (EZrAotScalarLocalKind *)malloc((size_t)slotCount * sizeof(*slotKinds));
        if (facts->declaredKinds != ZR_NULL) {
            memcpy(facts->declaredKinds, slotKinds, (size_t)slotCount * sizeof(*slotKinds));
        }
    }
}

static const SZrTypeValue *backend_aot_c_scalar_locals_get_constant_value(const SZrFunction *function,
                                                                          TZrInt32 constantIndex) {
    if (function == ZR_NULL || constantIndex < 0 || (TZrUInt32)constantIndex >= function->constantValueLength ||
        function->constantValueList == ZR_NULL) {
        return ZR_NULL;
    }

    return &function->constantValueList[constantIndex];
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_kind_from_immediate_constant(
        const SZrTypeValue *constantValue) {
    if (constantValue == ZR_NULL) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    if (ZR_VALUE_IS_TYPE_BOOL(constantValue->type)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
    }
    if (ZR_VALUE_IS_TYPE_SIGNED_INT(constantValue->type)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_I64;
    }
    if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(constantValue->type)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_U64;
    }
    if (ZR_VALUE_IS_TYPE_FLOAT(constantValue->type)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_F64;
    }

    return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
}

static TZrBool backend_aot_c_scalar_locals_find_exec_block_bounds(const SZrAotExecIrFunction *functionIr,
                                                                  TZrUInt32 execInstructionIndex,
                                                                  TZrUInt32 *outBlockStart,
                                                                  TZrUInt32 *outBlockEnd);

static TZrBool backend_aot_c_scalar_locals_find_exec_block_index_and_bounds(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 execInstructionIndex,
        TZrUInt32 *outBlockIndex,
        TZrUInt32 *outBlockStart,
        TZrUInt32 *outBlockEnd);

static TZrBool backend_aot_c_scalar_locals_result_can_skip_value_slot_kind(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 slot,
        TZrUInt32 execInstructionIndex,
        EZrAotScalarLocalKind expectedKind);

static TZrBool backend_aot_c_scalar_locals_instruction_overwrites_slot_as_any_scalar(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot);

static TZrBool backend_aot_c_scalar_locals_find_exec_block_bounds(const SZrAotExecIrFunction *functionIr,
                                                                  TZrUInt32 execInstructionIndex,
                                                                  TZrUInt32 *outBlockStart,
                                                                  TZrUInt32 *outBlockEnd) {
    TZrUInt32 blockIndex;

    return backend_aot_c_scalar_locals_find_exec_block_index_and_bounds(
            functionIr, execInstructionIndex, &blockIndex, outBlockStart, outBlockEnd);
}

static TZrBool backend_aot_c_scalar_locals_find_exec_block_index_and_bounds(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 execInstructionIndex,
        TZrUInt32 *outBlockIndex,
        TZrUInt32 *outBlockStart,
        TZrUInt32 *outBlockEnd) {
    TZrUInt32 blockIndex;

    if (functionIr == ZR_NULL ||
        functionIr->basicBlocks == ZR_NULL ||
        outBlockIndex == ZR_NULL ||
        outBlockStart == ZR_NULL ||
        outBlockEnd == ZR_NULL) {
        return ZR_FALSE;
    }

    for (blockIndex = 0u; blockIndex < functionIr->basicBlockCount; blockIndex++) {
        const SZrAotExecIrBasicBlock *block = &functionIr->basicBlocks[blockIndex];
        TZrUInt32 blockEnd = block->firstExecInstructionIndex + block->instructionCount;
        if (execInstructionIndex >= block->firstExecInstructionIndex && execInstructionIndex < blockEnd) {
            *outBlockIndex = blockIndex;
            *outBlockStart = block->firstExecInstructionIndex;
            *outBlockEnd = blockEnd;
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

/* Fusing instructions leaves the record of a removed one on its successor, so check that a record belongs here. */
static TZrBool backend_aot_c_scalar_locals_semir_describes_exec_instruction(
        const SZrFunction *function,
        const SZrSemIrInstruction *record,
        TZrUInt32 execInstructionIndex) {
    const TZrInstruction *instruction;
    TZrUInt32 typedOpcode;

    if (record->execInstructionIndex != execInstructionIndex || function->instructionsList == ZR_NULL ||
        execInstructionIndex >= function->instructionsLength) {
        return ZR_FALSE;
    }
    instruction = &function->instructionsList[execInstructionIndex];
    return (TZrBool)(record->destinationSlot == instruction->instruction.operandExtra &&
                     (!compiler_semir_typed_opcode((EZrInstructionCode)instruction->instruction.operationCode,
                                                   &typedOpcode) ||
                      record->opcode == typedOpcode));
}

/* Null when the function has no store or memory runs out. The caller then looks at all records. */
static const struct SZrAotScalarLocalFacts *backend_aot_c_scalar_locals_semir_chains(
        const SZrAotExecIrFunction *functionIr) {
    struct SZrAotScalarLocalFacts *facts = functionIr != ZR_NULL ? functionIr->scalarLocalFacts : ZR_NULL;
    const SZrFunction *function;

    if (facts == ZR_NULL || facts->firstSemIrOfInstruction != ZR_NULL) {
        return facts;
    }
    function = functionIr->function;
    if (function->semIrInstructionLength == 0u || function->instructionsLength == 0u) {
        return ZR_NULL;
    }
    facts->firstSemIrOfInstruction = (TZrUInt32 *)calloc(function->instructionsLength, sizeof(TZrUInt32));
    facts->nextSemIrOfRecord = (TZrUInt32 *)calloc(function->semIrInstructionLength, sizeof(TZrUInt32));
    if (facts->firstSemIrOfInstruction == ZR_NULL || facts->nextSemIrOfRecord == ZR_NULL) {
        free(facts->firstSemIrOfInstruction);
        free(facts->nextSemIrOfRecord);
        facts->firstSemIrOfInstruction = ZR_NULL;
        facts->nextSemIrOfRecord = ZR_NULL;
        return ZR_NULL;
    }
    for (TZrUInt32 record = function->semIrInstructionLength; record > 0u; record--) {
        TZrUInt32 instructionIndex = function->semIrInstructions[record - 1u].execInstructionIndex;

        if (instructionIndex < function->instructionsLength) {
            facts->nextSemIrOfRecord[record - 1u] = facts->firstSemIrOfInstruction[instructionIndex];
            facts->firstSemIrOfInstruction[instructionIndex] = record;
        }
    }
    return facts;
}

static void backend_aot_c_scalar_locals_record_semir_write(EZrAotScalarLocalKind *slotKinds,
                                                           TZrUInt32 slotCount,
                                                           const SZrFunction *function,
                                                           const SZrSemIrInstruction *record,
                                                           TZrUInt32 execInstructionIndex) {
    if (backend_aot_c_scalar_locals_semir_describes_exec_instruction(function, record, execInstructionIndex)) {
        backend_aot_c_scalar_locals_set_slot(
                slotKinds,
                slotCount,
                record->destinationSlot,
                backend_aot_c_scalar_locals_kind_for_semir_instruction(function, record));
    }
}

/* execInstructionIndex is an instruction of the function, which is the one of functionIr. */
static void backend_aot_c_scalar_locals_record_semir_writes_for_exec_instruction(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const SZrAotExecIrFunction *functionIr,
        const SZrFunction *function,
        TZrUInt32 execInstructionIndex) {
    const struct SZrAotScalarLocalFacts *chains;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->semIrInstructions == ZR_NULL) {
        return;
    }

    chains = backend_aot_c_scalar_locals_semir_chains(functionIr);
    if (chains != ZR_NULL) {
        for (TZrUInt32 record = chains->firstSemIrOfInstruction[execInstructionIndex]; record != 0u;
             record = chains->nextSemIrOfRecord[record - 1u]) {
            backend_aot_c_scalar_locals_record_semir_write(
                    slotKinds, slotCount, function, &function->semIrInstructions[record - 1u], execInstructionIndex);
        }
        return;
    }
    for (TZrUInt32 record = 0u; record < function->semIrInstructionLength; record++) {
        backend_aot_c_scalar_locals_record_semir_write(
                slotKinds, slotCount, function, &function->semIrInstructions[record], execInstructionIndex);
    }
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_semir_kind_for_exec_destination(
        const SZrFunction *function,
        TZrUInt32 execInstructionIndex,
        TZrUInt32 destinationSlot) {
    TZrUInt32 semIrInstructionIndex;
    EZrAotScalarLocalKind result = ZR_AOT_SCALAR_LOCAL_KIND_NONE;

    if (function == ZR_NULL || function->semIrInstructions == ZR_NULL) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    for (semIrInstructionIndex = 0u;
         semIrInstructionIndex < function->semIrInstructionLength;
         semIrInstructionIndex++) {
        const SZrSemIrInstruction *instruction = &function->semIrInstructions[semIrInstructionIndex];

        if (instruction->execInstructionIndex == execInstructionIndex &&
            instruction->destinationSlot == destinationSlot) {
            result = (EZrAotScalarLocalKind)(
                    result | backend_aot_c_scalar_locals_kind_for_semir_instruction(function, instruction));
        }
    }

    return result;
}

static void backend_aot_c_scalar_locals_record_generic_numeric_f64_binary_exec_write(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const EZrAotScalarLocalKind *declaredSlotKinds,
        const TZrInstruction *instruction) {
    TZrUInt32 destinationSlot;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (slotKinds == ZR_NULL ||
        declaredSlotKinds == ZR_NULL ||
        instruction == ZR_NULL ||
        ((EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(ADD) &&
         (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(SUB) &&
         (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(MUL) &&
         (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(DIV) &&
         (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(MOD))) {
        return;
    }

    destinationSlot = instruction->instruction.operandExtra;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    if (destinationSlot >= slotCount || leftSlot >= slotCount || rightSlot >= slotCount) {
        return;
    }

    if ((declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) == 0 ||
        (declaredSlotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) == 0 ||
        (declaredSlotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) == 0 ||
        (slotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) == 0 ||
        (slotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) == 0) {
        return;
    }

    backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_F64);
}

static void backend_aot_c_scalar_locals_record_generic_numeric_i64_binary_exec_write(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const EZrAotScalarLocalKind *declaredSlotKinds,
        const TZrInstruction *instruction) {
    TZrUInt32 destinationSlot;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (slotKinds == ZR_NULL ||
        declaredSlotKinds == ZR_NULL ||
        instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_instruction_is_generic_numeric_i64_binary_opcode(
                (EZrInstructionCode)instruction->instruction.operationCode)) {
        return;
    }

    destinationSlot = instruction->instruction.operandExtra;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    if (destinationSlot >= slotCount || leftSlot >= slotCount || rightSlot >= slotCount) {
        return;
    }

    if ((declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) == 0 ||
        (declaredSlotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) == 0 ||
        (declaredSlotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) == 0 ||
        (slotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) == 0 ||
        (slotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) == 0) {
        return;
    }

    backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_I64);
}

static void backend_aot_c_scalar_locals_record_generic_numeric_u64_binary_exec_write(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const EZrAotScalarLocalKind *declaredSlotKinds,
        const TZrInstruction *instruction) {
    TZrUInt32 destinationSlot;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (slotKinds == ZR_NULL ||
        declaredSlotKinds == ZR_NULL ||
        instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_instruction_is_generic_numeric_u64_binary_opcode(
                (EZrInstructionCode)instruction->instruction.operationCode)) {
        return;
    }

    destinationSlot = instruction->instruction.operandExtra;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    if (destinationSlot >= slotCount || leftSlot >= slotCount || rightSlot >= slotCount) {
        return;
    }

    if ((declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) == 0 ||
        (declaredSlotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) == 0 ||
        (declaredSlotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) == 0 ||
        (slotKinds[leftSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) == 0 ||
        (slotKinds[rightSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) == 0) {
        return;
    }

    backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_U64);
}

static void backend_aot_c_scalar_locals_record_generic_numeric_mixed_i64_u64_binary_exec_write(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const EZrAotScalarLocalKind *declaredSlotKinds,
        const TZrInstruction *instruction) {
    TZrUInt32 destinationSlot;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (slotKinds == ZR_NULL ||
        declaredSlotKinds == ZR_NULL ||
        instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_instruction_is_generic_numeric_mixed_i64_u64_binary_opcode(
                (EZrInstructionCode)instruction->instruction.operationCode)) {
        return;
    }

    destinationSlot = instruction->instruction.operandExtra;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    if (destinationSlot >= slotCount || leftSlot >= slotCount || rightSlot >= slotCount) {
        return;
    }

    if ((declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) == 0 ||
        !backend_aot_c_scalar_locals_kinds_form_mixed_i64_u64_numeric(
                declaredSlotKinds[leftSlot], declaredSlotKinds[rightSlot]) ||
        !backend_aot_c_scalar_locals_kinds_form_mixed_i64_u64_numeric(
                slotKinds[leftSlot], slotKinds[rightSlot])) {
        return;
    }

    backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_I64);
}

static void backend_aot_c_scalar_locals_record_generic_numeric_mixed_f64_binary_exec_write(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const EZrAotScalarLocalKind *declaredSlotKinds,
        const TZrInstruction *instruction) {
    TZrUInt32 destinationSlot;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (slotKinds == ZR_NULL ||
        declaredSlotKinds == ZR_NULL ||
        instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_instruction_is_generic_numeric_mixed_f64_binary_opcode(
                (EZrInstructionCode)instruction->instruction.operationCode)) {
        return;
    }

    destinationSlot = instruction->instruction.operandExtra;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    if (destinationSlot >= slotCount || leftSlot >= slotCount || rightSlot >= slotCount) {
        return;
    }

    if ((declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) == 0 ||
        !backend_aot_c_scalar_locals_kinds_form_mixed_f64_numeric(
                declaredSlotKinds[leftSlot], declaredSlotKinds[rightSlot]) ||
        !backend_aot_c_scalar_locals_kinds_form_mixed_f64_numeric(
                slotKinds[leftSlot], slotKinds[rightSlot])) {
        return;
    }

    backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_F64);
}

static void backend_aot_c_scalar_locals_record_generic_numeric_f64_unary_exec_write(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const EZrAotScalarLocalKind *declaredSlotKinds,
        const TZrInstruction *instruction) {
    TZrUInt32 destinationSlot;
    TZrUInt32 sourceSlot;

    if (slotKinds == ZR_NULL ||
        declaredSlotKinds == ZR_NULL ||
        instruction == ZR_NULL ||
        (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(NEG)) {
        return;
    }

    destinationSlot = instruction->instruction.operandExtra;
    sourceSlot = instruction->instruction.operand.operand1[0];
    if (destinationSlot >= slotCount || sourceSlot >= slotCount) {
        return;
    }

    if ((declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) == 0 ||
        (declaredSlotKinds[sourceSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) == 0 ||
        (slotKinds[sourceSlot] & ZR_AOT_SCALAR_LOCAL_KIND_F64) == 0) {
        return;
    }

    backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_F64);
}

static void backend_aot_c_scalar_locals_record_generic_numeric_i64_unary_exec_write(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const EZrAotScalarLocalKind *declaredSlotKinds,
        const TZrInstruction *instruction) {
    TZrUInt32 destinationSlot;
    TZrUInt32 sourceSlot;

    if (slotKinds == ZR_NULL ||
        declaredSlotKinds == ZR_NULL ||
        instruction == ZR_NULL ||
        (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(NEG)) {
        return;
    }

    destinationSlot = instruction->instruction.operandExtra;
    sourceSlot = instruction->instruction.operand.operand1[0];
    if (destinationSlot >= slotCount || sourceSlot >= slotCount) {
        return;
    }

    if ((declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) == 0 ||
        (declaredSlotKinds[sourceSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) == 0 ||
        (slotKinds[sourceSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) == 0) {
        return;
    }

    backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_I64);
}

static void backend_aot_c_scalar_locals_record_generic_numeric_u64_neg_to_i64_exec_write(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const EZrAotScalarLocalKind *declaredSlotKinds,
        const TZrInstruction *instruction) {
    TZrUInt32 destinationSlot;
    TZrUInt32 sourceSlot;

    if (slotKinds == ZR_NULL ||
        declaredSlotKinds == ZR_NULL ||
        instruction == ZR_NULL ||
        (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(NEG)) {
        return;
    }

    destinationSlot = instruction->instruction.operandExtra;
    sourceSlot = instruction->instruction.operand.operand1[0];
    if (destinationSlot >= slotCount || sourceSlot >= slotCount) {
        return;
    }

    if ((declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_I64) == 0 ||
        (declaredSlotKinds[sourceSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) == 0 ||
        (slotKinds[sourceSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) == 0) {
        return;
    }

    backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_I64);
}

static TZrBool backend_aot_c_scalar_locals_instruction_preserves_reaching_writes(
        const SZrFunction *function,
        const TZrInstruction *instruction) {
    TZrUInt32 stepFlags = backend_aot_c_step_flags_for_instruction(function, instruction);

    /* 融合迭代跳转虽属控制流，仍把 move-next 结果写进 operandExtra 帧槽；
     * 不能让之前的标量局部写入继续到达后面残留的 JUMP_IF。 */
    if (instruction != ZR_NULL &&
        (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE) ||
         instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE))) {
        return ZR_FALSE;
    }

    return (TZrBool)((stepFlags &
                      (ZR_AOT_EMITTER_STEP_FLAG_CONTROL_FLOW |
                       ZR_AOT_EMITTER_STEP_FLAG_RETURN)) != 0u);
}

static TZrBool backend_aot_c_scalar_locals_instruction_records_scalar_semir_write(
        EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(BITWISE_NOT):
        case ZR_INSTRUCTION_ENUM(BITWISE_AND):
        case ZR_INSTRUCTION_ENUM(BITWISE_OR):
        case ZR_INSTRUCTION_ENUM(BITWISE_XOR):
        case ZR_INSTRUCTION_ENUM(SHIFT_LEFT):
        case ZR_INSTRUCTION_ENUM(SHIFT_LEFT_INT):
        case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT):
        case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT_INT):
        case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_LEFT):
        case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_RIGHT):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static void backend_aot_c_scalar_locals_record_exec_instruction_write(EZrAotScalarLocalKind *slotKinds,
                                                                      TZrUInt32 slotCount,
                                                                      const EZrAotScalarLocalKind *declaredSlotKinds,
                                                                      const SZrAotExecIrFunction *functionIr,
                                                                      const SZrFunction *function,
                                                                      TZrUInt32 execInstructionIndex,
                                                                      TZrUInt32 observedSlot) {
    const TZrInstruction *instruction;
    EZrInstructionCode opcode;
    EZrAotScalarLocalKind kind;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL ||
        execInstructionIndex >= function->instructionsLength) {
        return;
    }

    backend_aot_c_scalar_locals_record_semir_writes_for_exec_instruction(
            slotKinds, slotCount, functionIr, function, execInstructionIndex);

    instruction = &function->instructionsList[execInstructionIndex];
    opcode = (EZrInstructionCode)instruction->instruction.operationCode;

    if (opcode == ZR_INSTRUCTION_ENUM(RESET_STACK_NULL)) {
        backend_aot_c_scalar_locals_set_slot(
                slotKinds, slotCount, instruction->instruction.operandExtra, ZR_AOT_SCALAR_LOCAL_KIND_NONE);
        return;
    }
    if (opcode == ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2)) {
        backend_aot_c_scalar_locals_set_slot(
                slotKinds, slotCount, instruction->instruction.operandExtra, ZR_AOT_SCALAR_LOCAL_KIND_NONE);
        backend_aot_c_scalar_locals_set_slot(
                slotKinds,
                slotCount,
                instruction->instruction.operand.operand1[0],
                ZR_AOT_SCALAR_LOCAL_KIND_NONE);
        return;
    }

    if (opcode == ZR_INSTRUCTION_OP_GET_CONSTANT) {
        TZrUInt32 destinationSlot = instruction->instruction.operandExtra;
        const SZrTypeValue *constantValue = backend_aot_c_scalar_locals_get_constant_value(
                function, instruction->instruction.operand.operand2[0]);
        kind = backend_aot_c_scalar_locals_kind_from_immediate_constant(constantValue);
        if (constantValue != ZR_NULL &&
            ZR_VALUE_IS_TYPE_SIGNED_INT(constantValue->type) &&
            declaredSlotKinds != ZR_NULL &&
            destinationSlot < slotCount &&
            (declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_U64) != 0) {
            kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_U64);
        }
        backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, kind);
        return;
    }

    kind = backend_aot_c_scalar_locals_kind_from_result_opcode(opcode);
    if (kind != ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
        backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, instruction->instruction.operandExtra, kind);
        return;
    }

    if (opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT)) {
        TZrUInt32 destinationSlot = instruction->instruction.operandExtra;
        if (declaredSlotKinds != ZR_NULL &&
            destinationSlot < slotCount &&
            (declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_BOOL) != 0) {
            backend_aot_c_scalar_locals_set_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
        }
        return;
    }
    if (opcode == ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL) ||
        opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL)) {
        TZrUInt32 destinationSlot = instruction->instruction.operandExtra;
        if (declaredSlotKinds != ZR_NULL &&
            destinationSlot < slotCount &&
            destinationSlot == observedSlot &&
            (declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_BOOL) != 0) {
            backend_aot_c_scalar_locals_set_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
        }
        return;
    }

    kind = backend_aot_c_scalar_locals_kind_from_conversion_opcode(opcode);
    if (kind != ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
        backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, instruction->instruction.operandExtra, kind);
        return;
    }

    kind = backend_aot_c_scalar_locals_kind_from_power_opcode(opcode);
    if (kind != ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
        backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, instruction->instruction.operandExtra, kind);
        return;
    }

    if (opcode == ZR_INSTRUCTION_ENUM(ADD) ||
        opcode == ZR_INSTRUCTION_ENUM(SUB) ||
        opcode == ZR_INSTRUCTION_ENUM(MUL) ||
        opcode == ZR_INSTRUCTION_ENUM(DIV) ||
        opcode == ZR_INSTRUCTION_ENUM(MOD)) {
        if (backend_aot_c_scalar_locals_instruction_is_generic_numeric_i64_binary_opcode(opcode)) {
            backend_aot_c_scalar_locals_record_generic_numeric_i64_binary_exec_write(
                    slotKinds, slotCount, declaredSlotKinds, instruction);
        }
        if (backend_aot_c_scalar_locals_instruction_is_generic_numeric_u64_binary_opcode(opcode)) {
            backend_aot_c_scalar_locals_record_generic_numeric_u64_binary_exec_write(
                    slotKinds, slotCount, declaredSlotKinds, instruction);
        }
        backend_aot_c_scalar_locals_record_generic_numeric_mixed_i64_u64_binary_exec_write(
                slotKinds, slotCount, declaredSlotKinds, instruction);
        backend_aot_c_scalar_locals_record_generic_numeric_mixed_f64_binary_exec_write(
                slotKinds, slotCount, declaredSlotKinds, instruction);
        backend_aot_c_scalar_locals_record_generic_numeric_f64_binary_exec_write(
                slotKinds, slotCount, declaredSlotKinds, instruction);
        return;
    }
    if (opcode == ZR_INSTRUCTION_ENUM(NEG)) {
        backend_aot_c_scalar_locals_record_generic_numeric_i64_unary_exec_write(
                slotKinds, slotCount, declaredSlotKinds, instruction);
        backend_aot_c_scalar_locals_record_generic_numeric_u64_neg_to_i64_exec_write(
                slotKinds, slotCount, declaredSlotKinds, instruction);
        backend_aot_c_scalar_locals_record_generic_numeric_f64_unary_exec_write(
                slotKinds, slotCount, declaredSlotKinds, instruction);
        return;
    }

    if (backend_aot_c_scalar_locals_instruction_is_call_result_write(opcode)) {
        TZrUInt32 destinationSlot = instruction->instruction.operandExtra;
        /* An optional member call can resolve to unrelated callable return
         * types. A primitive previously stored in this temporary is no proof
         * of the new result's type. Keep the boxed result authoritative. */
        if (ZrCore_Function_FindOptionalReceiverCallSite(function, execInstructionIndex) != ZR_NULL) {
            backend_aot_c_scalar_locals_set_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_NONE);
            return;
        }
        if (backend_aot_c_scalar_call_result_has_nonprimitive_type(
                    function,
                    scalar_call_result_callee(function, execInstructionIndex),
                    execInstructionIndex,
                    destinationSlot)) {
            backend_aot_c_scalar_locals_set_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_NONE);
            return;
        }
        kind = backend_aot_c_scalar_locals_kind_from_call_result_callee(
                function, execInstructionIndex);
        /* A slot-wide kind cannot establish the type of this new definition. */
        backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, kind);
        return;
    }

    if (backend_aot_c_scalar_locals_instruction_is_stack_copy(opcode)) {
        TZrInt32 sourceSlotSigned = instruction->instruction.operand.operand2[0];
        TZrUInt32 sourceSlot;
        TZrUInt32 destinationSlot;
        EZrAotScalarLocalKind sourceKind;

        if (sourceSlotSigned < 0) {
            return;
        }

        destinationSlot = instruction->instruction.operandExtra;
        sourceSlot = (TZrUInt32)sourceSlotSigned;
        if (sourceSlot >= slotCount || destinationSlot >= slotCount) {
            return;
        }

        sourceKind = slotKinds[sourceSlot];
        if (sourceKind == ZR_AOT_SCALAR_LOCAL_KIND_NONE &&
            declaredSlotKinds != ZR_NULL &&
            ((functionIr != ZR_NULL && sourceSlot < functionIr->frameLayout.parameterCount) ||
             sourceSlot < function->parameterCount)) {
            /* A reused slot has several declared kinds. The copy writes the parameter's own. */
            sourceKind = backend_aot_c_scalar_locals_kind_from_static_type(
                    backend_aot_c_scalar_stack_copy_parameter_static_type(function, sourceSlot));
        }
        backend_aot_c_scalar_locals_set_slot(
                slotKinds, slotCount, destinationSlot, sourceKind);
        return;
    }

    if (backend_aot_c_scalar_locals_instruction_records_scalar_semir_write(opcode) &&
        backend_aot_c_scalar_locals_semir_kind_for_exec_destination(
                function,
                execInstructionIndex,
                instruction->instruction.operandExtra) != ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
        return;
    }

    if (backend_aot_c_scalar_locals_instruction_preserves_reaching_writes(function, instruction)) {
        return;
    }

    if (instruction->instruction.operandExtra < slotCount) {
        backend_aot_c_scalar_locals_set_slot(
                slotKinds,
                slotCount,
                instruction->instruction.operandExtra,
                ZR_AOT_SCALAR_LOCAL_KIND_NONE);
    }
}

static void backend_aot_c_scalar_locals_record_exec_instruction_bool_value_write(
        EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount,
        const EZrAotScalarLocalKind *declaredSlotKinds,
        const SZrAotExecIrFunction *functionIr,
        const SZrFunction *function,
        TZrUInt32 execInstructionIndex,
        TZrUInt32 observedSlot) {
    const TZrInstruction *instruction;
    EZrInstructionCode opcode;
    TZrUInt32 destinationSlot;

    if (slotKinds == ZR_NULL || function == ZR_NULL || function->instructionsList == ZR_NULL ||
        execInstructionIndex >= function->instructionsLength) {
        return;
    }

    backend_aot_c_scalar_locals_record_semir_writes_for_exec_instruction(
            slotKinds, slotCount, functionIr, function, execInstructionIndex);

    instruction = &function->instructionsList[execInstructionIndex];
    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    destinationSlot = instruction->instruction.operandExtra;

    if (opcode == ZR_INSTRUCTION_ENUM(RESET_STACK_NULL)) {
        backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_NONE);
        return;
    }
    if (opcode == ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2)) {
        backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_NONE);
        backend_aot_c_scalar_locals_set_slot(
                slotKinds,
                slotCount,
                instruction->instruction.operand.operand1[0],
                ZR_AOT_SCALAR_LOCAL_KIND_NONE);
        return;
    }

    if (opcode == ZR_INSTRUCTION_OP_GET_CONSTANT) {
        const SZrTypeValue *constantValue = backend_aot_c_scalar_locals_get_constant_value(
                function, instruction->instruction.operand.operand2[0]);
        if (constantValue != ZR_NULL && ZR_VALUE_IS_TYPE_BOOL(constantValue->type)) {
            backend_aot_c_scalar_locals_set_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
        }
        return;
    }

    if (opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT)) {
        if (declaredSlotKinds != ZR_NULL &&
            destinationSlot < slotCount &&
            (declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_BOOL) != 0) {
            backend_aot_c_scalar_locals_set_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
        }
        return;
    }

    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
        {
            if (declaredSlotKinds != ZR_NULL &&
                destinationSlot < slotCount &&
                destinationSlot == observedSlot &&
                (declaredSlotKinds[destinationSlot] & ZR_AOT_SCALAR_LOCAL_KIND_BOOL) != 0) {
                backend_aot_c_scalar_locals_set_slot(
                        slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
            }
            return;
        }

        case ZR_INSTRUCTION_ENUM(LOGICAL_AND):
        case ZR_INSTRUCTION_ENUM(LOGICAL_OR):
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_FLOAT:
            backend_aot_c_scalar_locals_set_slot(
                    slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
            return;
        default:
            break;
    }

    if (backend_aot_c_scalar_locals_instruction_is_call_result_write(opcode)) {
        EZrAotScalarLocalKind resultKind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;

        if (ZrCore_Function_FindOptionalReceiverCallSite(function, execInstructionIndex) == ZR_NULL &&
            backend_aot_c_scalar_locals_instruction_can_write_typed_direct_call_result(opcode)) {
            resultKind = backend_aot_c_scalar_locals_kind_from_call_result_callee(
                    function, execInstructionIndex);
        }

        backend_aot_c_scalar_locals_set_slot(
                slotKinds,
                slotCount,
                destinationSlot,
                resultKind == ZR_AOT_SCALAR_LOCAL_KIND_BOOL
                        ? ZR_AOT_SCALAR_LOCAL_KIND_BOOL
                        : ZR_AOT_SCALAR_LOCAL_KIND_NONE);
        return;
    }

    if (backend_aot_c_scalar_locals_instruction_is_stack_copy(opcode)) {
        TZrInt32 sourceSlotSigned = instruction->instruction.operand.operand2[0];
        TZrUInt32 sourceSlot;

        if (sourceSlotSigned < 0 || destinationSlot >= slotCount) {
            return;
        }

        sourceSlot = (TZrUInt32)sourceSlotSigned;
        if (sourceSlot >= slotCount) {
            return;
        }

        backend_aot_c_scalar_locals_set_slot(slotKinds, slotCount, destinationSlot, slotKinds[sourceSlot]);
        return;
    }

    if (backend_aot_c_scalar_locals_instruction_preserves_reaching_writes(function, instruction)) {
        return;
    }

    if (destinationSlot < slotCount) {
        backend_aot_c_scalar_locals_set_slot(
                slotKinds, slotCount, destinationSlot, ZR_AOT_SCALAR_LOCAL_KIND_NONE);
    }
}

/* A fused instruction also writes the slots that it loads. */
static void backend_aot_c_scalar_locals_record_fused_loads(EZrAotScalarLocalKind *slotKinds,
                                                           const EZrAotScalarLocalKind *declaredKinds,
                                                           TZrUInt32 slotCount,
                                                           const TZrInstruction *instruction) {
    TZrUInt32 slots[2];
    TZrUInt32 count = backend_aot_c_fused_load_slots(instruction, slots);

    for (TZrUInt32 index = 0u; index < count; index++) {
        if (slots[index] < slotCount && slots[index] != instruction->instruction.operandExtra) {
            backend_aot_c_scalar_locals_set_slot(
                    slotKinds, slotCount, slots[index],
                    (EZrAotScalarLocalKind)(declaredKinds != ZR_NULL
                                                    ? declaredKinds[slots[index]] & ZR_AOT_SCALAR_LOCAL_KIND_I64
                                                    : ZR_AOT_SCALAR_LOCAL_KIND_NONE));
        }
    }
}

static void backend_aot_c_scalar_locals_record_range_state(
        EZrAotScalarLocalKind *slotKinds,
        const EZrAotScalarLocalKind *declaredKinds,
        const SZrFunction *function,
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 slotCount,
        TZrUInt32 firstExecInstructionIndex,
        TZrUInt32 endExecInstructionIndex,
        TZrBool boolValueOnly) {
    TZrUInt32 instructionIndex;

    if (slotKinds == ZR_NULL ||
        function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        firstExecInstructionIndex > endExecInstructionIndex) {
        return;
    }
    if (endExecInstructionIndex > function->instructionsLength) {
        endExecInstructionIndex = (TZrUInt32)function->instructionsLength;
    }

    for (instructionIndex = firstExecInstructionIndex;
         instructionIndex < endExecInstructionIndex;
         instructionIndex++) {
        TZrUInt32 observedSlot = function->instructionsList[instructionIndex].instruction.operandExtra;

        backend_aot_c_scalar_locals_record_fused_loads(
                slotKinds, declaredKinds, slotCount, &function->instructionsList[instructionIndex]);
        if (boolValueOnly) {
            backend_aot_c_scalar_locals_record_exec_instruction_bool_value_write(
                    slotKinds,
                    slotCount,
                    declaredKinds,
                    functionIr,
                    function,
                    instructionIndex,
                    observedSlot);
        } else {
            backend_aot_c_scalar_locals_record_exec_instruction_write(
                    slotKinds,
                    slotCount,
                    declaredKinds,
                    functionIr,
                    function,
                    instructionIndex,
                    observedSlot);
        }
        backend_aot_c_scalar_locals_clear_captured_slots(slotKinds, slotCount, function);
        /* Without a declared local there is nothing that could be current. */
        if (declaredKinds != ZR_NULL && observedSlot < slotCount &&
            declaredKinds[observedSlot] == ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
            slotKinds[observedSlot] = ZR_AOT_SCALAR_LOCAL_KIND_NONE;
        }
    }
}

static void backend_aot_c_scalar_locals_mark_reachable_blocks(const SZrAotExecIrFunction *functionIr,
                                                              TZrBool *reachableBlocks) {
    TZrBool changed;

    if (functionIr == ZR_NULL ||
        functionIr->basicBlocks == ZR_NULL ||
        functionIr->basicBlockCount == 0u ||
        reachableBlocks == ZR_NULL) {
        return;
    }

    reachableBlocks[0] = ZR_TRUE;
    do {
        TZrUInt32 blockIndex;

        changed = ZR_FALSE;
        for (blockIndex = 0u; blockIndex < functionIr->basicBlockCount; blockIndex++) {
            const SZrAotExecIrBasicBlock *block = &functionIr->basicBlocks[blockIndex];
            TZrUInt32 successorIndex;

            if (!reachableBlocks[blockIndex]) {
                continue;
            }

            for (successorIndex = 0u; successorIndex < block->successorCount; successorIndex++) {
                TZrUInt32 successorBlockIndex = block->successorBlockIndices[successorIndex];
                if (successorBlockIndex < functionIr->basicBlockCount &&
                    !reachableBlocks[successorBlockIndex]) {
                    reachableBlocks[successorBlockIndex] = ZR_TRUE;
                    changed = ZR_TRUE;
                }
            }
        }
    } while (changed);
}

static TZrBool backend_aot_c_scalar_locals_compute_block_entry_state(
        const SZrAotExecIrFunction *functionIr,
        const SZrFunction *function,
        TZrUInt32 slotCount,
        TZrUInt32 targetBlockIndex,
        TZrBool boolValueOnly,
        EZrAotScalarLocalKind *outEntryKinds) {
    EZrAotScalarLocalKind **cachedKinds;
    EZrAotScalarLocalKind *declaredKinds;
    EZrAotScalarLocalKind *blockInKinds;
    EZrAotScalarLocalKind *blockOutKinds;
    EZrAotScalarLocalKind *mergedKinds;
    EZrAotScalarLocalKind *transferredKinds;
    TZrBool *reachableBlocks;
    size_t stateCount;
    TZrUInt32 blockIndex;
    TZrBool changed;

    if (functionIr == ZR_NULL ||
        function == ZR_NULL ||
        functionIr->basicBlocks == ZR_NULL ||
        functionIr->basicBlockCount == 0u ||
        targetBlockIndex >= functionIr->basicBlockCount ||
        slotCount == 0u ||
        outEntryKinds == ZR_NULL) {
        return ZR_FALSE;
    }
    cachedKinds = functionIr->scalarLocalFacts != ZR_NULL
                          ? &functionIr->scalarLocalFacts->blockEntryKinds[boolValueOnly ? 1 : 0]
                          : ZR_NULL;
    if (cachedKinds != ZR_NULL && *cachedKinds != ZR_NULL) {
        memcpy(outEntryKinds,
               *cachedKinds + (size_t)targetBlockIndex * slotCount,
               (size_t)slotCount * sizeof(EZrAotScalarLocalKind));
        return ZR_TRUE;
    }
    if ((size_t)functionIr->basicBlockCount > ((size_t)-1) / (size_t)slotCount) {
        return ZR_FALSE;
    }

    stateCount = (size_t)functionIr->basicBlockCount * (size_t)slotCount;
    declaredKinds = (EZrAotScalarLocalKind *)calloc((size_t)slotCount, sizeof(EZrAotScalarLocalKind));
    blockInKinds = (EZrAotScalarLocalKind *)calloc(stateCount, sizeof(EZrAotScalarLocalKind));
    blockOutKinds = (EZrAotScalarLocalKind *)calloc(stateCount, sizeof(EZrAotScalarLocalKind));
    mergedKinds = (EZrAotScalarLocalKind *)calloc((size_t)slotCount, sizeof(EZrAotScalarLocalKind));
    transferredKinds = (EZrAotScalarLocalKind *)calloc((size_t)slotCount, sizeof(EZrAotScalarLocalKind));
    reachableBlocks = (TZrBool *)calloc((size_t)functionIr->basicBlockCount, sizeof(TZrBool));
    if (declaredKinds == ZR_NULL || blockInKinds == ZR_NULL || blockOutKinds == ZR_NULL ||
        mergedKinds == ZR_NULL || transferredKinds == ZR_NULL || reachableBlocks == ZR_NULL) {
        free(declaredKinds);
        free(blockInKinds);
        free(blockOutKinds);
        free(mergedKinds);
        free(transferredKinds);
        free(reachableBlocks);
        return ZR_FALSE;
    }

    /* 声明候选类型来自静态事实，到达写入仍须沿可达 CFG 边取交集。 */
    backend_aot_c_scalar_locals_record_all(declaredKinds, slotCount, functionIr);
    backend_aot_c_scalar_locals_mark_reachable_blocks(functionIr, reachableBlocks);
    for (blockIndex = 1u; blockIndex < functionIr->basicBlockCount; blockIndex++) {
        if (reachableBlocks[blockIndex]) {
            TZrUInt32 slotIndex;
            EZrAotScalarLocalKind topKind = (EZrAotScalarLocalKind)(
                    ZR_AOT_SCALAR_LOCAL_KIND_BOOL |
                    ZR_AOT_SCALAR_LOCAL_KIND_I64 |
                    ZR_AOT_SCALAR_LOCAL_KIND_U64 |
                    ZR_AOT_SCALAR_LOCAL_KIND_F64);

            for (slotIndex = 0u; slotIndex < slotCount; slotIndex++) {
                blockInKinds[(size_t)blockIndex * slotCount + slotIndex] = topKind;
                blockOutKinds[(size_t)blockIndex * slotCount + slotIndex] = topKind;
            }
        }
    }
    do {
        changed = ZR_FALSE;
        for (blockIndex = 0u; blockIndex < functionIr->basicBlockCount; blockIndex++) {
            const SZrAotExecIrBasicBlock *block = &functionIr->basicBlocks[blockIndex];
            EZrAotScalarLocalKind *blockIn = blockInKinds + (size_t)blockIndex * slotCount;
            EZrAotScalarLocalKind *blockOut = blockOutKinds + (size_t)blockIndex * slotCount;
            TZrBool hasReachablePredecessor = ZR_FALSE;
            TZrUInt32 predecessorIndex;

            memset(mergedKinds, 0, (size_t)slotCount * sizeof(EZrAotScalarLocalKind));
            if (blockIndex != 0u && reachableBlocks[blockIndex]) {
                for (predecessorIndex = 0u;
                     predecessorIndex < functionIr->basicBlockCount;
                     predecessorIndex++) {
                    const SZrAotExecIrBasicBlock *predecessor =
                            &functionIr->basicBlocks[predecessorIndex];
                    TZrUInt32 successorIndex;

                    if (!reachableBlocks[predecessorIndex]) {
                        continue;
                    }
                    for (successorIndex = 0u;
                         successorIndex < predecessor->successorCount;
                         successorIndex++) {
                        TZrUInt32 slotIndex;
                        const EZrAotScalarLocalKind *predecessorOut;

                        if (predecessor->successorBlockIndices[successorIndex] != blockIndex) {
                            continue;
                        }
                        predecessorOut = blockOutKinds + (size_t)predecessorIndex * slotCount;
                        /* 仅保留每条可达前驱都已定义的标量种类。 */
                        if (!hasReachablePredecessor) {
                            memcpy(mergedKinds,
                                   predecessorOut,
                                   (size_t)slotCount * sizeof(EZrAotScalarLocalKind));
                            hasReachablePredecessor = ZR_TRUE;
                        } else {
                            for (slotIndex = 0u; slotIndex < slotCount; slotIndex++) {
                                mergedKinds[slotIndex] = (EZrAotScalarLocalKind)(
                                        mergedKinds[slotIndex] & predecessorOut[slotIndex]);
                            }
                        }
                        break;
                    }
                }
            }

            if (memcmp(blockIn,
                       mergedKinds,
                       (size_t)slotCount * sizeof(EZrAotScalarLocalKind)) != 0) {
                memcpy(blockIn,
                       mergedKinds,
                       (size_t)slotCount * sizeof(EZrAotScalarLocalKind));
                changed = ZR_TRUE;
            }

            memcpy(transferredKinds,
                   mergedKinds,
                   (size_t)slotCount * sizeof(EZrAotScalarLocalKind));
            if (reachableBlocks[blockIndex]) {
                backend_aot_c_scalar_locals_record_range_state(
                        transferredKinds,
                        declaredKinds,
                        function,
                        functionIr,
                        slotCount,
                        block->firstExecInstructionIndex,
                        block->firstExecInstructionIndex + block->instructionCount,
                        boolValueOnly);
            }
            if (memcmp(blockOut,
                       transferredKinds,
                       (size_t)slotCount * sizeof(EZrAotScalarLocalKind)) != 0) {
                memcpy(blockOut,
                       transferredKinds,
                       (size_t)slotCount * sizeof(EZrAotScalarLocalKind));
                changed = ZR_TRUE;
            }
        }
    } while (changed);

    memcpy(outEntryKinds,
           blockInKinds + (size_t)targetBlockIndex * slotCount,
           (size_t)slotCount * sizeof(EZrAotScalarLocalKind));
    free(declaredKinds);
    if (cachedKinds != ZR_NULL) {
        *cachedKinds = blockInKinds;
    } else {
        free(blockInKinds);
    }
    free(blockOutKinds);
    free(mergedKinds);
    free(transferredKinds);
    free(reachableBlocks);
    return ZR_TRUE;
}

static TZrUInt32 backend_aot_c_scalar_locals_compute_slot_count(const SZrAotExecIrFunction *functionIr) {
    const SZrFunction *function;
    TZrUInt32 slotCount;
    TZrUInt32 index;

    if (functionIr == ZR_NULL) {
        return 0u;
    }

    function = functionIr->function;
    slotCount = functionIr->frameLayout.generatedFrameSlotCount;
    if (function != ZR_NULL && function->stackSize > slotCount) {
        slotCount = function->stackSize;
    }

    if (function != ZR_NULL && function->typedLocalBindings != ZR_NULL) {
        for (index = 0u; index < function->typedLocalBindingLength; index++) {
            TZrUInt32 slot = function->typedLocalBindings[index].stackSlot;
            if (backend_aot_c_scalar_locals_slot_is_valid(slot) && slot + 1u > slotCount) {
                slotCount = slot + 1u;
            }
        }
    }

    if (function != ZR_NULL && function->semIrInstructions != ZR_NULL) {
        for (index = 0u; index < function->semIrInstructionLength; index++) {
            TZrUInt32 slot = function->semIrInstructions[index].destinationSlot;
            if (backend_aot_c_scalar_locals_slot_is_valid(slot) && slot + 1u > slotCount) {
                slotCount = slot + 1u;
            }
        }
    }

    if (function != ZR_NULL && function->instructionsList != ZR_NULL) {
        for (index = 0u; index < function->instructionsLength; index++) {
            const TZrInstruction *instruction = &function->instructionsList[index];
            EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
            EZrAotScalarLocalKind kind = backend_aot_c_scalar_locals_kind_from_conversion_opcode(opcode);
            EZrAotScalarLocalKind resultKind = backend_aot_c_scalar_locals_kind_from_result_opcode(opcode);
            TZrUInt32 slot = instruction->instruction.operandExtra;
            TZrInt32 sourceSlotSigned = instruction->instruction.operand.operand2[0];
            if (kind != ZR_AOT_SCALAR_LOCAL_KIND_NONE &&
                backend_aot_c_scalar_locals_slot_is_valid(slot) &&
                slot + 1u > slotCount) {
                slotCount = slot + 1u;
            }
            if (resultKind != ZR_AOT_SCALAR_LOCAL_KIND_NONE &&
                backend_aot_c_scalar_locals_slot_is_valid(slot) &&
                slot + 1u > slotCount) {
                slotCount = slot + 1u;
            }
            if (backend_aot_c_scalar_locals_instruction_is_stack_copy(opcode)) {
                if (backend_aot_c_scalar_locals_slot_is_valid(slot) && slot + 1u > slotCount) {
                    slotCount = slot + 1u;
                }
                if (sourceSlotSigned >= 0) {
                    TZrUInt32 sourceSlot = (TZrUInt32)sourceSlotSigned;
                    if (backend_aot_c_scalar_locals_slot_is_valid(sourceSlot) && sourceSlot + 1u > slotCount) {
                        slotCount = sourceSlot + 1u;
                    }
                }
            }
        }
    }

    return slotCount;
}

static TZrUInt32 backend_aot_c_scalar_locals_slot_count(const SZrAotExecIrFunction *functionIr) {
    struct SZrAotScalarLocalFacts *facts = functionIr != ZR_NULL ? functionIr->scalarLocalFacts : ZR_NULL;

    if (facts == ZR_NULL) {
        return backend_aot_c_scalar_locals_compute_slot_count(functionIr);
    }
    if (!facts->hasSlotCount) {
        facts->slotCount = backend_aot_c_scalar_locals_compute_slot_count(functionIr);
        facts->hasSlotCount = ZR_TRUE;
    }
    return facts->slotCount;
}

TZrBool backend_aot_c_scalar_locals_instruction_writes_primitive(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 execInstructionIndex,
        TZrUInt32 slot) {
    const SZrFunction *function;
    EZrAotScalarLocalKind *slotKinds;
    EZrAotScalarLocalKind *declaredKinds;
    TZrUInt32 slotCount;
    TZrBool result;

    if (functionIr == ZR_NULL || functionIr->function == ZR_NULL ||
        functionIr->genericDivisionMayReturnNull || functionIr->function->exceptionHandlerCount > 0) {
        return ZR_FALSE;
    }
    function = functionIr->function;
    slotCount = backend_aot_c_scalar_locals_slot_count(functionIr);
    if (slot >= slotCount || execInstructionIndex >= function->instructionsLength) {
        return ZR_FALSE;
    }

    slotKinds = (EZrAotScalarLocalKind *)calloc(
            (size_t)slotCount, sizeof(*slotKinds));
    declaredKinds = (EZrAotScalarLocalKind *)calloc(
            (size_t)slotCount, sizeof(*declaredKinds));
    if (slotKinds == ZR_NULL || declaredKinds == ZR_NULL) {
        free(slotKinds);
        free(declaredKinds);
        return ZR_FALSE;
    }

    backend_aot_c_scalar_locals_record_all(
            declaredKinds, slotCount, functionIr);
    for (TZrUInt32 sourceSlot = 0u; sourceSlot < slotCount; sourceSlot++) {
        if (backend_aot_c_scalar_locals_has_bool_slot(functionIr, sourceSlot) &&
            backend_aot_c_scalar_locals_bool_written_before(
                    functionIr, sourceSlot, execInstructionIndex)) {
            slotKinds[sourceSlot] = (EZrAotScalarLocalKind)(
                    slotKinds[sourceSlot] | ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
        }
        if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, sourceSlot) &&
            backend_aot_c_scalar_locals_i64_written_before(
                    functionIr, sourceSlot, execInstructionIndex)) {
            slotKinds[sourceSlot] = (EZrAotScalarLocalKind)(
                    slotKinds[sourceSlot] | ZR_AOT_SCALAR_LOCAL_KIND_I64);
        }
        if (backend_aot_c_scalar_locals_has_u64_slot(functionIr, sourceSlot) &&
            backend_aot_c_scalar_locals_u64_written_before(
                    functionIr, sourceSlot, execInstructionIndex)) {
            slotKinds[sourceSlot] = (EZrAotScalarLocalKind)(
                    slotKinds[sourceSlot] | ZR_AOT_SCALAR_LOCAL_KIND_U64);
        }
        if (backend_aot_c_scalar_locals_has_f64_slot(functionIr, sourceSlot) &&
            backend_aot_c_scalar_locals_f64_written_before(
                    functionIr, sourceSlot, execInstructionIndex)) {
            slotKinds[sourceSlot] = (EZrAotScalarLocalKind)(
                    slotKinds[sourceSlot] | ZR_AOT_SCALAR_LOCAL_KIND_F64);
        }
    }

    slotKinds[slot] = ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    backend_aot_c_scalar_locals_record_exec_instruction_write(
            slotKinds, slotCount, declaredKinds, functionIr, function,
            execInstructionIndex, slot);
    backend_aot_c_scalar_locals_clear_captured_slots(slotKinds, slotCount, function);
    result = (TZrBool)(slotKinds[slot] != ZR_AOT_SCALAR_LOCAL_KIND_NONE);
    free(slotKinds);
    free(declaredKinds);
    return result;
}

static TZrBool backend_aot_c_scalar_locals_has_any(const EZrAotScalarLocalKind *slotKinds, TZrUInt32 slotCount) {
    TZrUInt32 slot;

    if (slotKinds == ZR_NULL) {
        return ZR_FALSE;
    }

    for (slot = 0u; slot < slotCount; slot++) {
        if (slotKinds[slot] != ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static void backend_aot_c_scalar_locals_write_declaration(FILE *file,
                                                          TZrUInt32 slot,
                                                          EZrAotScalarLocalKind kind) {
    if ((kind & ZR_AOT_SCALAR_LOCAL_KIND_BOOL) != 0) {
        fprintf(file, "    TZrBool zr_aot_b%u = ZR_FALSE;\n", (unsigned)slot);
    }
    if ((kind & ZR_AOT_SCALAR_LOCAL_KIND_I64) != 0) {
        fprintf(file, "    TZrInt64 zr_aot_s%u = (TZrInt64)0;\n", (unsigned)slot);
    }
    if ((kind & ZR_AOT_SCALAR_LOCAL_KIND_U64) != 0) {
        fprintf(file, "    TZrUInt64 zr_aot_u%u = (TZrUInt64)0u;\n", (unsigned)slot);
    }
    if ((kind & ZR_AOT_SCALAR_LOCAL_KIND_F64) != 0) {
        fprintf(file, "    TZrFloat64 zr_aot_f%u = 0.0;\n", (unsigned)slot);
    }
}

void backend_aot_write_c_scalar_locals(FILE *file, const SZrAotExecIrFunction *functionIr) {
    const SZrFunction *function;
    EZrAotScalarLocalKind *slotKinds;
    TZrUInt32 slotCount;
    TZrUInt32 slot;

    if (file == ZR_NULL || functionIr == ZR_NULL || functionIr->function == ZR_NULL) {
        return;
    }

    function = functionIr->function;
    slotCount = backend_aot_c_scalar_locals_slot_count(functionIr);
    if (slotCount == 0u) {
        return;
    }

    slotKinds = (EZrAotScalarLocalKind *)calloc((size_t)slotCount, sizeof(EZrAotScalarLocalKind));
    if (slotKinds == ZR_NULL) {
        return;
    }

    backend_aot_c_scalar_locals_record_all(slotKinds, slotCount, functionIr);

    if (backend_aot_c_scalar_locals_has_any(slotKinds, slotCount)) {
        fprintf(file, "    /* zr_aot_scalar_locals_begin */\n");
        for (slot = 0u; slot < slotCount; slot++) {
            backend_aot_c_scalar_locals_write_declaration(file, slot, slotKinds[slot]);
        }
        fprintf(file, "    /* zr_aot_scalar_locals_end */\n");
    }

    free(slotKinds);
}

static TZrBool backend_aot_c_scalar_locals_has_slot_kind(const SZrAotExecIrFunction *functionIr,
                                                         TZrUInt32 slot,
                                                         EZrAotScalarLocalKind expectedKind) {
    const SZrFunction *function;
    EZrAotScalarLocalKind *slotKinds;
    EZrAotScalarLocalKind kind;
    TZrUInt32 slotCount;

    if (functionIr == ZR_NULL ||
        functionIr->function == ZR_NULL ||
        !backend_aot_c_scalar_locals_slot_is_valid(slot)) {
        return ZR_FALSE;
    }

    function = functionIr->function;
    slotCount = backend_aot_c_scalar_locals_slot_count(functionIr);
    if (slot >= slotCount) {
        return ZR_FALSE;
    }

    slotKinds = (EZrAotScalarLocalKind *)calloc((size_t)slotCount, sizeof(EZrAotScalarLocalKind));
    if (slotKinds == ZR_NULL) {
        return ZR_FALSE;
    }

    backend_aot_c_scalar_locals_record_all(slotKinds, slotCount, functionIr);
    kind = slotKinds[slot];
    free(slotKinds);

    return (TZrBool)((kind & expectedKind) == expectedKind);
}

TZrBool backend_aot_c_scalar_locals_has_bool_slot(const SZrAotExecIrFunction *functionIr, TZrUInt32 slot) {
    return backend_aot_c_scalar_locals_has_slot_kind(functionIr, slot, ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
}

TZrBool backend_aot_c_scalar_locals_has_f64_slot(const SZrAotExecIrFunction *functionIr, TZrUInt32 slot) {
    return backend_aot_c_scalar_locals_has_slot_kind(functionIr, slot, ZR_AOT_SCALAR_LOCAL_KIND_F64);
}

TZrBool backend_aot_c_scalar_locals_has_i64_slot(const SZrAotExecIrFunction *functionIr, TZrUInt32 slot) {
    return backend_aot_c_scalar_locals_has_slot_kind(functionIr, slot, ZR_AOT_SCALAR_LOCAL_KIND_I64);
}

TZrBool backend_aot_c_scalar_locals_has_u64_slot(const SZrAotExecIrFunction *functionIr, TZrUInt32 slot) {
    return backend_aot_c_scalar_locals_has_slot_kind(functionIr, slot, ZR_AOT_SCALAR_LOCAL_KIND_U64);
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_declared_single_primitive_slot_kind(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 slot) {
    EZrAotScalarLocalKind kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;

    if (backend_aot_c_scalar_locals_has_bool_slot(functionIr, slot)) {
        kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
    }
    if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot)) {
        kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_I64);
    }
    if (backend_aot_c_scalar_locals_has_u64_slot(functionIr, slot)) {
        kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_U64);
    }
    if (backend_aot_c_scalar_locals_has_f64_slot(functionIr, slot)) {
        kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_F64);
    }

    return backend_aot_c_scalar_locals_single_primitive_kind(kind);
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_written_single_primitive_slot_kind(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 slot,
        TZrUInt32 instructionIndex) {
    EZrAotScalarLocalKind kind = ZR_AOT_SCALAR_LOCAL_KIND_NONE;

    if (backend_aot_c_scalar_locals_has_bool_slot(functionIr, slot) &&
        backend_aot_c_scalar_locals_bool_value_written_before(functionIr, slot, instructionIndex)) {
        kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
    }
    if (backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot) &&
        backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex)) {
        kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_I64);
    }
    if (backend_aot_c_scalar_locals_has_u64_slot(functionIr, slot) &&
        backend_aot_c_scalar_locals_u64_written_before(functionIr, slot, instructionIndex)) {
        kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_U64);
    }
    if (backend_aot_c_scalar_locals_has_f64_slot(functionIr, slot) &&
        backend_aot_c_scalar_locals_f64_written_before(functionIr, slot, instructionIndex)) {
        kind = (EZrAotScalarLocalKind)(kind | ZR_AOT_SCALAR_LOCAL_KIND_F64);
    }

    return backend_aot_c_scalar_locals_single_primitive_kind(kind);
}

static TZrBool backend_aot_c_scalar_locals_primitive_slot_kind_written_before(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 slot,
        TZrUInt32 instructionIndex,
        EZrAotScalarLocalKind kind) {
    switch (kind) {
        case ZR_AOT_SCALAR_LOCAL_KIND_BOOL:
            return backend_aot_c_scalar_locals_bool_value_written_before(functionIr, slot, instructionIndex);
        case ZR_AOT_SCALAR_LOCAL_KIND_I64:
            return backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex);
        case ZR_AOT_SCALAR_LOCAL_KIND_U64:
            return backend_aot_c_scalar_locals_u64_written_before(functionIr, slot, instructionIndex);
        case ZR_AOT_SCALAR_LOCAL_KIND_F64:
            return backend_aot_c_scalar_locals_f64_written_before(functionIr, slot, instructionIndex);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_generic_equality_consumer_reads_slot_kind(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot,
        EZrAotScalarLocalKind expectedKind) {
    EZrInstructionCode opcode;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;
    EZrAotScalarLocalKind leftKind;
    EZrAotScalarLocalKind rightKind;

    if (instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_kind_is_single_primitive(expectedKind)) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (opcode != ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL) &&
        opcode != ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL)) {
        return ZR_FALSE;
    }

    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    if (leftSlot != slot && rightSlot != slot) {
        return ZR_FALSE;
    }
    if (!backend_aot_c_scalar_locals_has_bool_slot(functionIr, instruction->instruction.operandExtra)) {
        return ZR_FALSE;
    }

    if (backend_aot_c_scalar_locals_has_slot_kind(functionIr, leftSlot, expectedKind) &&
        backend_aot_c_scalar_locals_has_slot_kind(functionIr, rightSlot, expectedKind)) {
        return ZR_TRUE;
    }

    leftKind = backend_aot_c_scalar_locals_declared_single_primitive_slot_kind(functionIr, leftSlot);
    rightKind = backend_aot_c_scalar_locals_declared_single_primitive_slot_kind(functionIr, rightSlot);
    if (!backend_aot_c_scalar_locals_kind_is_single_primitive(leftKind) ||
        !backend_aot_c_scalar_locals_kind_is_single_primitive(rightKind)) {
        return ZR_FALSE;
    }

    if (leftSlot == slot) {
        return (TZrBool)(leftKind == expectedKind);
    }
    return (TZrBool)(rightKind == expectedKind);
}

static TZrBool backend_aot_c_scalar_locals_generic_equality_consumer_reads_slot_kind_for_live_value(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 instructionIndex,
        TZrUInt32 slot,
        EZrAotScalarLocalKind expectedKind) {
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;
    EZrAotScalarLocalKind leftKind;
    EZrAotScalarLocalKind rightKind;

    if (!backend_aot_c_scalar_locals_generic_equality_consumer_reads_slot_kind(
                functionIr, instruction, slot, expectedKind)) {
        return ZR_FALSE;
    }

    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    if (backend_aot_c_scalar_locals_has_slot_kind(functionIr, leftSlot, expectedKind) &&
        backend_aot_c_scalar_locals_has_slot_kind(functionIr, rightSlot, expectedKind)) {
        return (TZrBool)(backend_aot_c_scalar_locals_primitive_slot_kind_written_before(
                                 functionIr, leftSlot, instructionIndex, expectedKind) &&
                         backend_aot_c_scalar_locals_primitive_slot_kind_written_before(
                                 functionIr, rightSlot, instructionIndex, expectedKind));
    }

    leftKind = backend_aot_c_scalar_locals_written_single_primitive_slot_kind(
            functionIr, leftSlot, instructionIndex);
    rightKind = backend_aot_c_scalar_locals_written_single_primitive_slot_kind(
            functionIr, rightSlot, instructionIndex);

    return (TZrBool)(backend_aot_c_scalar_locals_kind_is_single_primitive(leftKind) &&
                     backend_aot_c_scalar_locals_kind_is_single_primitive(rightKind) &&
                     ((leftSlot == slot && leftKind == expectedKind) ||
                      (rightSlot == slot && rightKind == expectedKind)));
}

static TZrBool backend_aot_c_scalar_locals_generic_truthiness_consumer_mentions_slot(
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
            return (TZrBool)(instruction->instruction.operandExtra == slot);
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_generic_truthiness_consumer_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot,
        EZrAotScalarLocalKind expectedKind) {
    EZrInstructionCode opcode;

    if (!backend_aot_c_scalar_locals_generic_truthiness_consumer_mentions_slot(instruction, slot) ||
        !backend_aot_c_scalar_locals_has_slot_kind(functionIr, slot, expectedKind)) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return backend_aot_c_scalar_locals_has_bool_slot(
                    functionIr, instruction->instruction.operandExtra);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_kind_written_before(const SZrAotExecIrFunction *functionIr,
                                                               TZrUInt32 slot,
                                                               TZrUInt32 execInstructionIndex,
                                                               EZrAotScalarLocalKind expectedKind) {
    const SZrFunction *function;
    EZrAotScalarLocalKind *declaredKinds;
    EZrAotScalarLocalKind *reachingKinds;
    TZrUInt32 slotCount;
    TZrUInt32 blockIndex;
    TZrUInt32 blockStart;
    TZrUInt32 blockEnd;
    TZrBool result;

    if (functionIr == ZR_NULL ||
        functionIr->function == ZR_NULL ||
        functionIr->genericDivisionMayReturnNull || functionIr->function->exceptionHandlerCount > 0 ||
        !backend_aot_c_scalar_locals_slot_is_valid(slot)) {
        return ZR_FALSE;
    }

    function = functionIr->function;
    slotCount = backend_aot_c_scalar_locals_slot_count(functionIr);
    if (slot >= slotCount ||
        !backend_aot_c_scalar_locals_find_exec_block_index_and_bounds(
                functionIr, execInstructionIndex, &blockIndex, &blockStart, &blockEnd)) {
        return ZR_FALSE;
    }

    (void)blockEnd;
    declaredKinds = (EZrAotScalarLocalKind *)calloc(
            (size_t)slotCount, sizeof(EZrAotScalarLocalKind));
    reachingKinds = (EZrAotScalarLocalKind *)calloc(
            (size_t)slotCount, sizeof(EZrAotScalarLocalKind));
    if (declaredKinds == ZR_NULL || reachingKinds == ZR_NULL) {
        free(declaredKinds);
        free(reachingKinds);
        return ZR_FALSE;
    }

    backend_aot_c_scalar_locals_record_all(declaredKinds, slotCount, functionIr);
    result = backend_aot_c_scalar_locals_compute_block_entry_state(
            functionIr,
            function,
            slotCount,
            blockIndex,
            ZR_FALSE,
            reachingKinds);
    if (result) {
        backend_aot_c_scalar_locals_record_range_state(
                reachingKinds,
                declaredKinds,
                function,
                functionIr,
                slotCount,
                blockStart,
                execInstructionIndex,
                ZR_FALSE);
        result = (TZrBool)((reachingKinds[slot] & expectedKind) == expectedKind);
    }

    free(declaredKinds);
    free(reachingKinds);
    return result;
}

TZrBool backend_aot_c_scalar_locals_bool_written_before(const SZrAotExecIrFunction *functionIr,
                                                        TZrUInt32 slot,
                                                        TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_kind_written_before(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
}

TZrBool backend_aot_c_scalar_locals_bool_value_written_before(const SZrAotExecIrFunction *functionIr,
                                                              TZrUInt32 slot,
                                                              TZrUInt32 execInstructionIndex) {
    const SZrFunction *function;
    EZrAotScalarLocalKind *declaredKinds;
    EZrAotScalarLocalKind *reachingKinds;
    TZrUInt32 slotCount;
    TZrUInt32 blockIndex;
    TZrUInt32 blockStart;
    TZrUInt32 blockEnd;
    TZrBool result;

    if (functionIr == ZR_NULL ||
        functionIr->function == ZR_NULL ||
        !backend_aot_c_scalar_locals_slot_is_valid(slot)) {
        return ZR_FALSE;
    }
    if (!backend_aot_c_scalar_locals_kind_written_before(
                functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_BOOL)) {
        return ZR_FALSE;
    }

    function = functionIr->function;
    slotCount = backend_aot_c_scalar_locals_slot_count(functionIr);
    if (slot >= slotCount ||
        !backend_aot_c_scalar_locals_find_exec_block_index_and_bounds(
                functionIr, execInstructionIndex, &blockIndex, &blockStart, &blockEnd)) {
        return ZR_FALSE;
    }

    (void)blockEnd;
    declaredKinds = (EZrAotScalarLocalKind *)calloc(
            (size_t)slotCount, sizeof(EZrAotScalarLocalKind));
    reachingKinds = (EZrAotScalarLocalKind *)calloc(
            (size_t)slotCount, sizeof(EZrAotScalarLocalKind));
    if (declaredKinds == ZR_NULL || reachingKinds == ZR_NULL) {
        free(declaredKinds);
        free(reachingKinds);
        return ZR_FALSE;
    }

    backend_aot_c_scalar_locals_record_all(declaredKinds, slotCount, functionIr);
    result = backend_aot_c_scalar_locals_compute_block_entry_state(
            functionIr,
            function,
            slotCount,
            blockIndex,
            ZR_TRUE,
            reachingKinds);
    if (result) {
        backend_aot_c_scalar_locals_record_range_state(
                reachingKinds,
                declaredKinds,
                function,
                functionIr,
                slotCount,
                blockStart,
                execInstructionIndex,
                ZR_TRUE);
        result = (TZrBool)((reachingKinds[slot] & ZR_AOT_SCALAR_LOCAL_KIND_BOOL) != 0);
    }

    free(declaredKinds);
    free(reachingKinds);
    return result;
}

TZrBool backend_aot_c_scalar_locals_f64_written_before(const SZrAotExecIrFunction *functionIr,
                                                       TZrUInt32 slot,
                                                       TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_kind_written_before(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_F64);
}

TZrBool backend_aot_c_scalar_locals_i64_written_before(const SZrAotExecIrFunction *functionIr,
                                                       TZrUInt32 slot,
                                                       TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_kind_written_before(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_I64);
}

TZrBool backend_aot_c_scalar_locals_u64_written_before(const SZrAotExecIrFunction *functionIr,
                                                       TZrUInt32 slot,
                                                       TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_kind_written_before(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_U64);
}

TZrBool backend_aot_c_scalar_locals_slot_is_captured(const SZrFunction *function, TZrUInt32 slot) {
    if (function == ZR_NULL || function->childFunctionList == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 childIndex = 0u; childIndex < function->childFunctionLength; childIndex++) {
        const SZrFunction *child = &function->childFunctionList[childIndex];

        if (child->closureValueList == ZR_NULL) {
            continue;
        }
        for (TZrUInt32 index = 0u; index < child->closureValueLength; index++) {
            if (child->closureValueList[index].inStack &&
                child->closureValueList[index].index == slot) {
                return ZR_TRUE;
            }
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_function_exports_slot(const SZrFunction *function, TZrUInt32 slot) {
    TZrUInt32 exportIndex;

    if (function == ZR_NULL || function->exportedVariables == ZR_NULL) {
        return ZR_FALSE;
    }

    for (exportIndex = 0u; exportIndex < function->exportedVariableLength; exportIndex++) {
        if (function->exportedVariables[exportIndex].stackSlot == slot) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_function_is_constructor(const SZrFunction *function) {
    if (function == ZR_NULL || function->functionName == ZR_NULL) {
        return ZR_FALSE;
    }

    return (TZrBool)(ZrCore_NativeString_Compare(ZrCore_String_GetNativeString(function->functionName),
                                                 "constructor") == 0);
}

static TZrBool backend_aot_c_scalar_locals_can_return_kind_local(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 slot,
        TZrUInt32 execInstructionIndex,
        EZrAotScalarLocalKind expectedKind,
        TZrBool requireCallableReturnType) {
    const SZrFunction *function;
    const SZrFunctionTypedTypeRef *callableReturnType;

    if (functionIr == ZR_NULL || functionIr->function == ZR_NULL) {
        return ZR_FALSE;
    }

    function = functionIr->function;
    callableReturnType = backend_aot_exec_ir_callable_return_type(functionIr);
    if (!backend_aot_c_scalar_locals_has_slot_kind(functionIr, slot, expectedKind) ||
        function->exceptionHandlerCount > 0 ||
        backend_aot_c_scalar_locals_function_exports_slot(function, slot) ||
        backend_aot_c_scalar_locals_function_is_constructor(function)) {
        return ZR_FALSE;
    }

    if (requireCallableReturnType &&
        (callableReturnType == ZR_NULL ||
         backend_aot_c_scalar_locals_kind_from_type_ref(callableReturnType) != expectedKind)) {
        return ZR_FALSE;
    }

    return backend_aot_c_scalar_locals_kind_written_before(functionIr,
                                                           slot,
                                                           execInstructionIndex,
                                                           expectedKind);
}

TZrBool backend_aot_c_scalar_locals_can_direct_return_i64_local(const SZrAotExecIrFunction *functionIr,
                                                                TZrUInt32 slot,
                                                                TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_can_return_kind_local(functionIr,
                                                             slot,
                                                             execInstructionIndex,
                                                             ZR_AOT_SCALAR_LOCAL_KIND_I64,
                                                             ZR_FALSE);
}

TZrBool backend_aot_c_scalar_locals_can_direct_return_bool_local(const SZrAotExecIrFunction *functionIr,
                                                                 TZrUInt32 slot,
                                                                 TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_can_return_kind_local(functionIr,
                                                             slot,
                                                             execInstructionIndex,
                                                             ZR_AOT_SCALAR_LOCAL_KIND_BOOL,
                                                             ZR_TRUE);
}

TZrBool backend_aot_c_scalar_locals_can_direct_return_u64_local(const SZrAotExecIrFunction *functionIr,
                                                                TZrUInt32 slot,
                                                                TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_can_return_kind_local(functionIr,
                                                             slot,
                                                             execInstructionIndex,
                                                             ZR_AOT_SCALAR_LOCAL_KIND_U64,
                                                             ZR_TRUE);
}

TZrBool backend_aot_c_scalar_locals_can_direct_return_f64_local(const SZrAotExecIrFunction *functionIr,
                                                                TZrUInt32 slot,
                                                                TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_can_return_kind_local(functionIr,
                                                             slot,
                                                             execInstructionIndex,
                                                             ZR_AOT_SCALAR_LOCAL_KIND_F64,
                                                             ZR_TRUE);
}

TZrBool backend_aot_c_scalar_locals_can_infer_return_bool_local(const SZrAotExecIrFunction *functionIr,
                                                                TZrUInt32 slot,
                                                                TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_can_return_kind_local(functionIr,
                                                             slot,
                                                             execInstructionIndex,
                                                             ZR_AOT_SCALAR_LOCAL_KIND_BOOL,
                                                             ZR_FALSE);
}

TZrBool backend_aot_c_scalar_locals_can_infer_return_u64_local(const SZrAotExecIrFunction *functionIr,
                                                               TZrUInt32 slot,
                                                               TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_can_return_kind_local(functionIr,
                                                             slot,
                                                             execInstructionIndex,
                                                             ZR_AOT_SCALAR_LOCAL_KIND_U64,
                                                             ZR_FALSE);
}

TZrBool backend_aot_c_scalar_locals_can_infer_return_f64_local(const SZrAotExecIrFunction *functionIr,
                                                               TZrUInt32 slot,
                                                               TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_can_return_kind_local(functionIr,
                                                             slot,
                                                             execInstructionIndex,
                                                             ZR_AOT_SCALAR_LOCAL_KIND_F64,
                                                             ZR_FALSE);
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_signed_local_consumer(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_OP_ADD_SIGNED:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_NEG_SIGNED:
        case ZR_INSTRUCTION_OP_SUB_SIGNED:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED:
        case ZR_INSTRUCTION_OP_MOD_SIGNED:
        case ZR_INSTRUCTION_OP_POW_SIGNED:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_LOAD_CONST:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_SIGNED_CONST:
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_signed_consumer_reads_slot(const TZrInstruction *instruction,
                                                                      TZrUInt32 slot) {
    EZrInstructionCode opcode;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];

    switch (opcode) {
        case ZR_INSTRUCTION_OP_NEG_SIGNED:
            return (TZrBool)(leftSlot == slot);
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_LOAD_CONST:
            return (TZrBool)(instruction->instruction.operand.operand0[0] == slot);
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK:
            return (TZrBool)(instruction->instruction.operand.operand0[0] == slot ||
                             instruction->instruction.operand.operand0[1] == slot);
        case ZR_INSTRUCTION_OP_ADD_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_SIGNED_CONST:
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
            return (TZrBool)(leftSlot == slot);
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
            return (TZrBool)(instruction->instruction.operandExtra == slot || leftSlot == slot);
        default:
            break;
    }

    return (TZrBool)(leftSlot == slot || rightSlot == slot);
}

static TZrBool backend_aot_c_scalar_locals_signed_consumer_destination_kind(
        EZrInstructionCode opcode,
        EZrAotScalarLocalKind *outKind) {
    if (outKind == ZR_NULL) {
        return ZR_FALSE;
    }

    switch (opcode) {
        case ZR_INSTRUCTION_OP_ADD_SIGNED:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_NEG_SIGNED:
        case ZR_INSTRUCTION_OP_SUB_SIGNED:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED:
        case ZR_INSTRUCTION_OP_MOD_SIGNED:
        case ZR_INSTRUCTION_OP_POW_SIGNED:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_LOAD_CONST:
            *outKind = ZR_AOT_SCALAR_LOCAL_KIND_I64;
            return ZR_TRUE;
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_SIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_SIGNED_CONST:
            *outKind = ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_signed_consumer_has_i64_operand_locals(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction) {
    EZrInstructionCode opcode;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];

    switch (opcode) {
        case ZR_INSTRUCTION_OP_NEG_SIGNED:
            return backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot);
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_LOAD_STACK_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK_LOAD_CONST:
            return backend_aot_c_scalar_locals_has_i64_slot(
                    functionIr, instruction->instruction.operand.operand0[0]);
        case ZR_INSTRUCTION_OP_ADD_SIGNED_LOAD_STACK:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_LOAD_STACK:
            return (TZrBool)(backend_aot_c_scalar_locals_has_i64_slot(
                                     functionIr, instruction->instruction.operand.operand0[0]) &&
                             backend_aot_c_scalar_locals_has_i64_slot(
                                     functionIr, instruction->instruction.operand.operand0[1]));
        case ZR_INSTRUCTION_OP_ADD_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_ADD_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_SUB_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_MUL_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_DIV_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_CONST:
        case ZR_INSTRUCTION_OP_MOD_SIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_SIGNED_CONST:
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
            return backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot);
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
            return (TZrBool)(backend_aot_c_scalar_locals_has_i64_slot(
                                     functionIr, instruction->instruction.operandExtra) &&
                             backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot));
        default:
            break;
    }

    return (TZrBool)(backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot) &&
                     backend_aot_c_scalar_locals_has_i64_slot(functionIr, rightSlot));
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_i64_local_consumer(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
        case ZR_INSTRUCTION_ENUM(ADD):
        case ZR_INSTRUCTION_ENUM(SUB):
        case ZR_INSTRUCTION_ENUM(MUL):
        case ZR_INSTRUCTION_ENUM(DIV):
        case ZR_INSTRUCTION_ENUM(MOD):
        case ZR_INSTRUCTION_ENUM(NEG):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(BITWISE_NOT):
        case ZR_INSTRUCTION_ENUM(BITWISE_AND):
        case ZR_INSTRUCTION_ENUM(BITWISE_OR):
        case ZR_INSTRUCTION_ENUM(BITWISE_XOR):
        case ZR_INSTRUCTION_ENUM(SHIFT_LEFT):
        case ZR_INSTRUCTION_ENUM(SHIFT_LEFT_INT):
        case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT):
        case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT_INT):
        case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_LEFT):
        case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_RIGHT):
        case ZR_INSTRUCTION_OP_TO_BOOL:
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_FLOAT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_UINT_SIGNED:
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return ZR_TRUE;
        default:
            return backend_aot_c_scalar_locals_instruction_is_signed_local_consumer(opcode);
    }
}

static TZrBool backend_aot_c_scalar_locals_generic_numeric_i64_binary_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    TZrUInt32 destinationSlot;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_instruction_is_generic_numeric_i64_binary_opcode(
                (EZrInstructionCode)instruction->instruction.operationCode)) {
        return ZR_FALSE;
    }

    destinationSlot = instruction->instruction.operandExtra;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    return (TZrBool)((leftSlot == slot || rightSlot == slot) &&
                     backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot) &&
                     backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot) &&
                      backend_aot_c_scalar_locals_has_i64_slot(functionIr, rightSlot));
}

static TZrBool backend_aot_c_scalar_locals_generic_numeric_i64_unary_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    TZrUInt32 destinationSlot;
    TZrUInt32 sourceSlot;

    if (instruction == ZR_NULL ||
        (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(NEG)) {
        return ZR_FALSE;
    }

    destinationSlot = instruction->instruction.operandExtra;
    sourceSlot = instruction->instruction.operand.operand1[0];
    return (TZrBool)(sourceSlot == slot &&
                     backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot) &&
                     backend_aot_c_scalar_locals_has_i64_slot(functionIr, sourceSlot));
}

static TZrBool backend_aot_c_scalar_locals_generic_numeric_u64_neg_to_i64_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    TZrUInt32 destinationSlot;
    TZrUInt32 sourceSlot;

    if (instruction == ZR_NULL ||
        (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(NEG)) {
        return ZR_FALSE;
    }

    destinationSlot = instruction->instruction.operandExtra;
    sourceSlot = instruction->instruction.operand.operand1[0];
    return (TZrBool)(sourceSlot == slot &&
                     backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot) &&
                     backend_aot_c_scalar_locals_has_u64_slot(functionIr, sourceSlot));
}

static TZrBool backend_aot_c_scalar_locals_generic_numeric_mixed_i64_u64_binary_has_operand_slots(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 leftSlot,
        TZrUInt32 rightSlot) {
    TZrBool leftIsI64 = backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot);
    TZrBool rightIsI64 = backend_aot_c_scalar_locals_has_i64_slot(functionIr, rightSlot);
    TZrBool leftIsU64 = backend_aot_c_scalar_locals_has_u64_slot(functionIr, leftSlot);
    TZrBool rightIsU64 = backend_aot_c_scalar_locals_has_u64_slot(functionIr, rightSlot);

    return (TZrBool)((leftIsI64 && rightIsU64) || (leftIsU64 && rightIsI64));
}

static TZrBool backend_aot_c_scalar_locals_generic_numeric_mixed_i64_u64_binary_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot,
        EZrAotScalarLocalKind expectedKind) {
    TZrUInt32 destinationSlot;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_instruction_is_generic_numeric_mixed_i64_u64_binary_opcode(
                (EZrInstructionCode)instruction->instruction.operationCode)) {
        return ZR_FALSE;
    }

    destinationSlot = instruction->instruction.operandExtra;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    return (TZrBool)((leftSlot == slot || rightSlot == slot) &&
                     backend_aot_c_scalar_locals_has_i64_slot(functionIr, destinationSlot) &&
                     backend_aot_c_scalar_locals_has_slot_kind(functionIr, slot, expectedKind) &&
                     backend_aot_c_scalar_locals_generic_numeric_mixed_i64_u64_binary_has_operand_slots(
                             functionIr, leftSlot, rightSlot));
}

static TZrBool backend_aot_c_scalar_locals_generic_numeric_mixed_f64_binary_has_operand_slots(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 leftSlot,
        TZrUInt32 rightSlot) {
    TZrBool leftIsF64 = backend_aot_c_scalar_locals_has_f64_slot(functionIr, leftSlot);
    TZrBool rightIsF64 = backend_aot_c_scalar_locals_has_f64_slot(functionIr, rightSlot);
    TZrBool leftIsInteger = (TZrBool)(backend_aot_c_scalar_locals_has_i64_slot(functionIr, leftSlot) ||
                                      backend_aot_c_scalar_locals_has_u64_slot(functionIr, leftSlot));
    TZrBool rightIsInteger = (TZrBool)(backend_aot_c_scalar_locals_has_i64_slot(functionIr, rightSlot) ||
                                       backend_aot_c_scalar_locals_has_u64_slot(functionIr, rightSlot));

    return (TZrBool)((leftIsF64 && rightIsInteger) || (rightIsF64 && leftIsInteger));
}

static TZrBool backend_aot_c_scalar_locals_generic_numeric_mixed_f64_binary_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot,
        EZrAotScalarLocalKind expectedKind) {
    TZrUInt32 destinationSlot;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_instruction_is_generic_numeric_mixed_f64_binary_opcode(
                (EZrInstructionCode)instruction->instruction.operationCode)) {
        return ZR_FALSE;
    }

    destinationSlot = instruction->instruction.operandExtra;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    return (TZrBool)((leftSlot == slot || rightSlot == slot) &&
                     backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot) &&
                     backend_aot_c_scalar_locals_has_slot_kind(functionIr, slot, expectedKind) &&
                     backend_aot_c_scalar_locals_generic_numeric_mixed_f64_binary_has_operand_slots(
                             functionIr, leftSlot, rightSlot));
}

static TZrBool backend_aot_c_scalar_locals_i64_consumer_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 instructionIndex,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (backend_aot_c_scalar_locals_instruction_is_signed_local_consumer(opcode)) {
        EZrAotScalarLocalKind destinationKind;

        return (TZrBool)(backend_aot_c_scalar_locals_signed_consumer_destination_kind(opcode, &destinationKind) &&
                         backend_aot_c_scalar_locals_has_slot_kind(
                                 functionIr, instruction->instruction.operandExtra, destinationKind) &&
                         backend_aot_c_scalar_locals_signed_consumer_has_i64_operand_locals(functionIr, instruction) &&
                         backend_aot_c_scalar_locals_signed_consumer_reads_slot(instruction, slot) &&
                         backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex));
    }

    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return (TZrBool)(backend_aot_c_scalar_locals_generic_truthiness_consumer_reads_slot(
                                     functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_I64) &&
                             backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex));
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
            return backend_aot_c_scalar_locals_generic_equality_consumer_reads_slot_kind_for_live_value(
                    functionIr,
                    instruction,
                    instructionIndex,
                    slot,
                    ZR_AOT_SCALAR_LOCAL_KIND_I64);
        case ZR_INSTRUCTION_ENUM(ADD):
        case ZR_INSTRUCTION_ENUM(SUB):
        case ZR_INSTRUCTION_ENUM(MUL):
        case ZR_INSTRUCTION_ENUM(DIV):
        case ZR_INSTRUCTION_ENUM(MOD):
            return (TZrBool)(backend_aot_c_scalar_locals_generic_numeric_i64_binary_reads_slot(
                                     functionIr, instruction, slot) ||
                             backend_aot_c_scalar_locals_generic_numeric_mixed_i64_u64_binary_reads_slot(
                                     functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_I64) ||
                             backend_aot_c_scalar_locals_generic_numeric_mixed_f64_binary_reads_slot(
                                     functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_I64));
        case ZR_INSTRUCTION_ENUM(NEG):
            return backend_aot_c_scalar_locals_generic_numeric_i64_unary_reads_slot(functionIr, instruction, slot);
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
            return (TZrBool)((instruction->instruction.operandExtra == slot ||
                              instruction->instruction.operand.operand1[0] == slot) &&
                             backend_aot_c_scalar_locals_i64_written_before(
                                     functionIr, instruction->instruction.operandExtra, instructionIndex) &&
                             backend_aot_c_scalar_locals_i64_written_before(
                                     functionIr, instruction->instruction.operand.operand1[0], instructionIndex));
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
            return (TZrBool)(instruction->instruction.operandExtra == slot &&
                             backend_aot_c_scalar_locals_i64_written_before(
                                     functionIr, instruction->instruction.operandExtra, instructionIndex));
        case ZR_INSTRUCTION_ENUM(BITWISE_NOT):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot &&
                             backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot) &&
                             backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex));
        case ZR_INSTRUCTION_ENUM(BITWISE_AND):
        case ZR_INSTRUCTION_ENUM(BITWISE_OR):
        case ZR_INSTRUCTION_ENUM(BITWISE_XOR):
            return (TZrBool)((instruction->instruction.operand.operand1[0] == slot ||
                              instruction->instruction.operand.operand1[1] == slot) &&
                             backend_aot_c_scalar_locals_has_i64_slot(functionIr, instruction->instruction.operandExtra) &&
                             backend_aot_c_scalar_locals_has_i64_slot(functionIr, instruction->instruction.operand.operand1[0]) &&
                             backend_aot_c_scalar_locals_has_i64_slot(functionIr, instruction->instruction.operand.operand1[1]) &&
                             backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex));
        case ZR_INSTRUCTION_ENUM(SHIFT_LEFT):
        case ZR_INSTRUCTION_ENUM(SHIFT_LEFT_INT):
        case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT):
        case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT_INT):
        case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_LEFT):
        case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_RIGHT):
            return (TZrBool)(((instruction->instruction.operand.operand1[1] == slot &&
                               backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot)) ||
                              (instruction->instruction.operand.operand1[0] == slot &&
                               backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot) &&
                               backend_aot_c_scalar_locals_has_i64_slot(
                                       functionIr, instruction->instruction.operandExtra))) &&
                             backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex));
        case ZR_INSTRUCTION_OP_TO_BOOL:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot &&
                             backend_aot_c_scalar_locals_has_bool_slot(
                                     functionIr, instruction->instruction.operandExtra) &&
                             backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex));
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_FLOAT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_UINT_SIGNED:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot &&
                             backend_aot_c_scalar_locals_i64_written_before(functionIr, slot, instructionIndex));
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return (TZrBool)(instruction->instruction.operand.operand2[0] == (TZrInt32)slot &&
                             backend_aot_c_scalar_locals_has_i64_slot(
                                     functionIr, instruction->instruction.operandExtra) &&
                             backend_aot_c_scalar_stack_copy_source_can_use_local(
                                     functionIr, slot, instructionIndex, ZR_STATIC_C_TYPE_I64));
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_i64_consumer_mentions_slot(const TZrInstruction *instruction,
                                                                      TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (backend_aot_c_scalar_locals_instruction_is_signed_local_consumer(opcode)) {
        return backend_aot_c_scalar_locals_signed_consumer_reads_slot(instruction, slot);
    }

    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return backend_aot_c_scalar_locals_generic_truthiness_consumer_mentions_slot(instruction, slot);
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot ||
                             instruction->instruction.operand.operand1[1] == slot);
        case ZR_INSTRUCTION_ENUM(ADD):
        case ZR_INSTRUCTION_ENUM(SUB):
        case ZR_INSTRUCTION_ENUM(MUL):
        case ZR_INSTRUCTION_ENUM(DIV):
        case ZR_INSTRUCTION_ENUM(MOD):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot ||
                             instruction->instruction.operand.operand1[1] == slot);
        case ZR_INSTRUCTION_ENUM(NEG):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
            return (TZrBool)(instruction->instruction.operandExtra == slot ||
                             instruction->instruction.operand.operand1[0] == slot);
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
            return (TZrBool)(instruction->instruction.operandExtra == slot);
        case ZR_INSTRUCTION_ENUM(BITWISE_NOT):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        case ZR_INSTRUCTION_ENUM(BITWISE_AND):
        case ZR_INSTRUCTION_ENUM(BITWISE_OR):
        case ZR_INSTRUCTION_ENUM(BITWISE_XOR):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot ||
                             instruction->instruction.operand.operand1[1] == slot);
        case ZR_INSTRUCTION_ENUM(SHIFT_LEFT):
        case ZR_INSTRUCTION_ENUM(SHIFT_LEFT_INT):
        case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT):
        case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT_INT):
        case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_LEFT):
        case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_RIGHT):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot ||
                             instruction->instruction.operand.operand1[1] == slot);
        case ZR_INSTRUCTION_OP_TO_BOOL:
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_FLOAT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_UINT_SIGNED:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return (TZrBool)(instruction->instruction.operand.operand2[0] == (TZrInt32)slot);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_bool_local_consumer(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):
        case ZR_INSTRUCTION_ENUM(LOGICAL_AND):
        case ZR_INSTRUCTION_ENUM(LOGICAL_OR):
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):
        case ZR_INSTRUCTION_OP_TO_BOOL:
        case ZR_INSTRUCTION_OP_TO_INT:
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_FLOAT:
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_bool_consumer_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):
            return (TZrBool)(instruction->instruction.operandExtra == slot);
        case ZR_INSTRUCTION_ENUM(LOGICAL_AND):
        case ZR_INSTRUCTION_ENUM(LOGICAL_OR):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot ||
                             instruction->instruction.operand.operand1[1] == slot);
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
            return backend_aot_c_scalar_locals_generic_equality_consumer_reads_slot_kind(
                    functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot ||
                             instruction->instruction.operand.operand1[1] == slot);
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot &&
                             backend_aot_c_scalar_locals_has_bool_slot(
                                     functionIr, instruction->instruction.operandExtra));
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        case ZR_INSTRUCTION_OP_TO_BOOL:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot &&
                             backend_aot_c_scalar_locals_has_bool_slot(
                                     functionIr, instruction->instruction.operandExtra));
        case ZR_INSTRUCTION_OP_TO_INT:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot &&
                             backend_aot_c_scalar_locals_has_i64_slot(
                                     functionIr, instruction->instruction.operandExtra));
        case ZR_INSTRUCTION_OP_TO_UINT:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot &&
                             backend_aot_c_scalar_locals_has_u64_slot(
                                     functionIr, instruction->instruction.operandExtra));
        case ZR_INSTRUCTION_OP_TO_FLOAT:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot &&
                             backend_aot_c_scalar_locals_has_f64_slot(
                                     functionIr, instruction->instruction.operandExtra));
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return (TZrBool)(instruction->instruction.operand.operand2[0] == (TZrInt32)slot &&
                             backend_aot_c_scalar_locals_has_bool_slot(
                                     functionIr, instruction->instruction.operandExtra));
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_bool_consumer_reads_slot_for_live_value(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 instructionIndex,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (!backend_aot_c_scalar_locals_bool_consumer_reads_slot(functionIr, instruction, slot)) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (opcode == ZR_INSTRUCTION_OP_GET_STACK ||
        opcode == ZR_INSTRUCTION_OP_SET_STACK) {
        return backend_aot_c_scalar_stack_copy_source_can_use_local(
                functionIr, slot, instructionIndex, ZR_STATIC_C_TYPE_BOOL);
    }

    return ZR_TRUE;
}

static TZrBool backend_aot_c_scalar_locals_bool_consumer_mentions_slot(const TZrInstruction *instruction,
                                                                       TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):
            return (TZrBool)(instruction->instruction.operandExtra == slot);
        case ZR_INSTRUCTION_ENUM(LOGICAL_AND):
        case ZR_INSTRUCTION_ENUM(LOGICAL_OR):
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot ||
                             instruction->instruction.operand.operand1[1] == slot);
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        case ZR_INSTRUCTION_OP_TO_BOOL:
        case ZR_INSTRUCTION_OP_TO_INT:
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_FLOAT:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return (TZrBool)(instruction->instruction.operand.operand2[0] == (TZrInt32)slot);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_f64_local_consumer(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
        case ZR_INSTRUCTION_ENUM(ADD):
        case ZR_INSTRUCTION_ENUM(SUB):
        case ZR_INSTRUCTION_ENUM(MUL):
        case ZR_INSTRUCTION_ENUM(DIV):
        case ZR_INSTRUCTION_ENUM(MOD):
        case ZR_INSTRUCTION_ENUM(NEG):
        case ZR_INSTRUCTION_OP_ADD_FLOAT:
        case ZR_INSTRUCTION_OP_NEG_FLOAT:
        case ZR_INSTRUCTION_OP_SUB_FLOAT:
        case ZR_INSTRUCTION_OP_MUL_FLOAT:
        case ZR_INSTRUCTION_OP_DIV_FLOAT:
        case ZR_INSTRUCTION_OP_MOD_FLOAT:
        case ZR_INSTRUCTION_OP_POW_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_TO_BOOL:
        case ZR_INSTRUCTION_OP_TO_INT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_UINT_FLOAT:
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_generic_numeric_f64_binary_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    TZrUInt32 destinationSlot;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (instruction == ZR_NULL ||
        ((EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(ADD) &&
         (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(SUB) &&
         (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(MUL) &&
         (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(DIV) &&
         (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(MOD))) {
        return ZR_FALSE;
    }

    destinationSlot = instruction->instruction.operandExtra;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    return (TZrBool)((leftSlot == slot || rightSlot == slot) &&
                     backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot) &&
                     backend_aot_c_scalar_locals_has_f64_slot(functionIr, leftSlot) &&
                     backend_aot_c_scalar_locals_has_f64_slot(functionIr, rightSlot));
}

static TZrBool backend_aot_c_scalar_locals_generic_numeric_f64_unary_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    TZrUInt32 destinationSlot;
    TZrUInt32 sourceSlot;

    if (instruction == ZR_NULL ||
        (EZrInstructionCode)instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(NEG)) {
        return ZR_FALSE;
    }

    destinationSlot = instruction->instruction.operandExtra;
    sourceSlot = instruction->instruction.operand.operand1[0];
    return (TZrBool)(sourceSlot == slot &&
                     backend_aot_c_scalar_locals_has_f64_slot(functionIr, destinationSlot) &&
                     backend_aot_c_scalar_locals_has_f64_slot(functionIr, sourceSlot));
}

static TZrBool backend_aot_c_scalar_locals_f64_consumer_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];

    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return backend_aot_c_scalar_locals_generic_truthiness_consumer_reads_slot(
                    functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_F64);
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
            return backend_aot_c_scalar_locals_generic_equality_consumer_reads_slot_kind(
                    functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_F64);
        case ZR_INSTRUCTION_ENUM(ADD):
            return (TZrBool)(backend_aot_c_scalar_locals_generic_numeric_f64_binary_reads_slot(
                                     functionIr, instruction, slot) ||
                             backend_aot_c_scalar_locals_generic_numeric_mixed_f64_binary_reads_slot(
                                     functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_F64));
        case ZR_INSTRUCTION_ENUM(SUB):
        case ZR_INSTRUCTION_ENUM(MUL):
        case ZR_INSTRUCTION_ENUM(DIV):
        case ZR_INSTRUCTION_ENUM(MOD):
            return (TZrBool)(backend_aot_c_scalar_locals_generic_numeric_f64_binary_reads_slot(
                                     functionIr, instruction, slot) ||
                             backend_aot_c_scalar_locals_generic_numeric_mixed_f64_binary_reads_slot(
                                     functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_F64));
        case ZR_INSTRUCTION_ENUM(NEG):
            return backend_aot_c_scalar_locals_generic_numeric_f64_unary_reads_slot(functionIr, instruction, slot);
        case ZR_INSTRUCTION_OP_ADD_FLOAT:
        case ZR_INSTRUCTION_OP_SUB_FLOAT:
        case ZR_INSTRUCTION_OP_MUL_FLOAT:
        case ZR_INSTRUCTION_OP_DIV_FLOAT:
        case ZR_INSTRUCTION_OP_MOD_FLOAT:
        case ZR_INSTRUCTION_OP_POW_FLOAT:
            return (TZrBool)((leftSlot == slot || rightSlot == slot) &&
                             backend_aot_c_scalar_locals_has_f64_slot(
                                     functionIr, instruction->instruction.operandExtra) &&
                             backend_aot_c_scalar_locals_has_f64_slot(functionIr, leftSlot) &&
                             backend_aot_c_scalar_locals_has_f64_slot(functionIr, rightSlot));
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_FLOAT:
            return (TZrBool)((leftSlot == slot || rightSlot == slot) &&
                             backend_aot_c_scalar_locals_has_bool_slot(
                                     functionIr, instruction->instruction.operandExtra) &&
                             backend_aot_c_scalar_locals_has_f64_slot(functionIr, leftSlot) &&
                             backend_aot_c_scalar_locals_has_f64_slot(functionIr, rightSlot));
        case ZR_INSTRUCTION_OP_NEG_FLOAT:
            return (TZrBool)(leftSlot == slot &&
                             backend_aot_c_scalar_locals_has_f64_slot(
                                     functionIr, instruction->instruction.operandExtra) &&
                             backend_aot_c_scalar_locals_has_f64_slot(functionIr, leftSlot));
        case ZR_INSTRUCTION_OP_TO_BOOL:
            return (TZrBool)(leftSlot == slot &&
                             backend_aot_c_scalar_locals_has_bool_slot(
                                     functionIr, instruction->instruction.operandExtra) &&
                             backend_aot_c_scalar_locals_has_f64_slot(functionIr, leftSlot));
        case ZR_INSTRUCTION_OP_TO_INT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_UINT_FLOAT:
            return (TZrBool)(leftSlot == slot &&
                             backend_aot_c_scalar_locals_has_f64_slot(functionIr, leftSlot));
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return (TZrBool)(instruction->instruction.operand.operand2[0] == (TZrInt32)slot &&
                             backend_aot_c_scalar_locals_has_f64_slot(
                                     functionIr, instruction->instruction.operandExtra));
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_f64_consumer_reads_slot_for_live_value(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 instructionIndex,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (!backend_aot_c_scalar_locals_f64_consumer_reads_slot(functionIr, instruction, slot)) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (opcode == ZR_INSTRUCTION_OP_GET_STACK ||
        opcode == ZR_INSTRUCTION_OP_SET_STACK) {
        return backend_aot_c_scalar_stack_copy_source_can_use_local(
                functionIr, slot, instructionIndex, ZR_STATIC_C_TYPE_F64);
    }
    if (opcode == ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL) ||
        opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL)) {
        return backend_aot_c_scalar_locals_generic_equality_consumer_reads_slot_kind_for_live_value(
                functionIr,
                instruction,
                instructionIndex,
                slot,
                ZR_AOT_SCALAR_LOCAL_KIND_F64);
    }

    return ZR_TRUE;
}

static TZrBool backend_aot_c_scalar_locals_f64_consumer_mentions_slot(const TZrInstruction *instruction,
                                                                      TZrUInt32 slot) {
    EZrInstructionCode opcode;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];

    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return backend_aot_c_scalar_locals_generic_truthiness_consumer_mentions_slot(instruction, slot);
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
        case ZR_INSTRUCTION_ENUM(ADD):
        case ZR_INSTRUCTION_ENUM(SUB):
        case ZR_INSTRUCTION_ENUM(MUL):
        case ZR_INSTRUCTION_ENUM(DIV):
        case ZR_INSTRUCTION_ENUM(MOD):
            return (TZrBool)(leftSlot == slot || rightSlot == slot);
        case ZR_INSTRUCTION_ENUM(NEG):
            return (TZrBool)(leftSlot == slot);
        case ZR_INSTRUCTION_OP_ADD_FLOAT:
        case ZR_INSTRUCTION_OP_SUB_FLOAT:
        case ZR_INSTRUCTION_OP_MUL_FLOAT:
        case ZR_INSTRUCTION_OP_DIV_FLOAT:
        case ZR_INSTRUCTION_OP_MOD_FLOAT:
        case ZR_INSTRUCTION_OP_POW_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_FLOAT:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_FLOAT:
            return (TZrBool)(leftSlot == slot || rightSlot == slot);
        case ZR_INSTRUCTION_OP_NEG_FLOAT:
        case ZR_INSTRUCTION_OP_TO_BOOL:
        case ZR_INSTRUCTION_OP_TO_INT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_UINT_FLOAT:
            return (TZrBool)(leftSlot == slot);
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return (TZrBool)(instruction->instruction.operand.operand2[0] == (TZrInt32)slot);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_generic_numeric_u64_binary_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    TZrUInt32 destinationSlot;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_instruction_is_generic_numeric_u64_binary_opcode(
                (EZrInstructionCode)instruction->instruction.operationCode)) {
        return ZR_FALSE;
    }

    destinationSlot = instruction->instruction.operandExtra;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    return (TZrBool)((leftSlot == slot || rightSlot == slot) &&
                     backend_aot_c_scalar_locals_has_u64_slot(functionIr, destinationSlot) &&
                     backend_aot_c_scalar_locals_has_u64_slot(functionIr, leftSlot) &&
                     backend_aot_c_scalar_locals_has_u64_slot(functionIr, rightSlot));
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_u64_local_consumer(EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
        case ZR_INSTRUCTION_ENUM(ADD):
        case ZR_INSTRUCTION_ENUM(SUB):
        case ZR_INSTRUCTION_ENUM(MUL):
        case ZR_INSTRUCTION_ENUM(DIV):
        case ZR_INSTRUCTION_ENUM(MOD):
        case ZR_INSTRUCTION_ENUM(NEG):
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED:
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_UNSIGNED:
        case ZR_INSTRUCTION_OP_DIV_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_DIV_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MOD_UNSIGNED:
        case ZR_INSTRUCTION_OP_POW_UNSIGNED:
        case ZR_INSTRUCTION_OP_MOD_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_MOD_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_BITWISE_NOT:
        case ZR_INSTRUCTION_OP_BITWISE_AND:
        case ZR_INSTRUCTION_OP_BITWISE_OR:
        case ZR_INSTRUCTION_OP_BITWISE_XOR:
        case ZR_INSTRUCTION_OP_SHIFT_LEFT:
        case ZR_INSTRUCTION_OP_SHIFT_LEFT_INT:
        case ZR_INSTRUCTION_OP_SHIFT_RIGHT:
        case ZR_INSTRUCTION_OP_SHIFT_RIGHT_INT:
        case ZR_INSTRUCTION_OP_BITWISE_SHIFT_LEFT:
        case ZR_INSTRUCTION_OP_BITWISE_SHIFT_RIGHT:
        case ZR_INSTRUCTION_OP_LOGICAL_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_LESS_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_GREATER_EQUAL_UNSIGNED:
        case ZR_INSTRUCTION_OP_TO_BOOL:
        case ZR_INSTRUCTION_OP_TO_INT:
        case ZR_INSTRUCTION_OP_TO_INT_UNSIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT:
        case ZR_INSTRUCTION_OP_TO_FLOAT_UNSIGNED:
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_u64_consumer_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];

    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return backend_aot_c_scalar_locals_generic_truthiness_consumer_reads_slot(
                    functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_U64);
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
            return backend_aot_c_scalar_locals_generic_equality_consumer_reads_slot_kind(
                    functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_U64);
        case ZR_INSTRUCTION_ENUM(ADD):
        case ZR_INSTRUCTION_ENUM(SUB):
        case ZR_INSTRUCTION_ENUM(MUL):
        case ZR_INSTRUCTION_ENUM(DIV):
        case ZR_INSTRUCTION_ENUM(MOD):
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED:
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_UNSIGNED:
        case ZR_INSTRUCTION_OP_MOD_UNSIGNED:
            return (TZrBool)(backend_aot_c_scalar_locals_generic_numeric_u64_binary_reads_slot(
                                     functionIr, instruction, slot) ||
                             backend_aot_c_scalar_locals_generic_numeric_mixed_i64_u64_binary_reads_slot(
                                     functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_U64) ||
                             backend_aot_c_scalar_locals_generic_numeric_mixed_f64_binary_reads_slot(
                                     functionIr, instruction, slot, ZR_AOT_SCALAR_LOCAL_KIND_U64));
        case ZR_INSTRUCTION_ENUM(NEG):
            return backend_aot_c_scalar_locals_generic_numeric_u64_neg_to_i64_reads_slot(functionIr, instruction, slot);
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_DIV_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MOD_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_MOD_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_BITWISE_NOT:
        case ZR_INSTRUCTION_OP_SHIFT_LEFT:
        case ZR_INSTRUCTION_OP_SHIFT_LEFT_INT:
        case ZR_INSTRUCTION_OP_SHIFT_RIGHT:
        case ZR_INSTRUCTION_OP_SHIFT_RIGHT_INT:
        case ZR_INSTRUCTION_OP_BITWISE_SHIFT_LEFT:
        case ZR_INSTRUCTION_OP_BITWISE_SHIFT_RIGHT:
        case ZR_INSTRUCTION_OP_TO_INT_UNSIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT_UNSIGNED:
            return (TZrBool)(leftSlot == slot);
        case ZR_INSTRUCTION_OP_TO_INT:
            return (TZrBool)(leftSlot == slot &&
                             backend_aot_c_scalar_locals_has_i64_slot(
                                     functionIr, instruction->instruction.operandExtra));
        case ZR_INSTRUCTION_OP_TO_FLOAT:
            return (TZrBool)(leftSlot == slot &&
                             backend_aot_c_scalar_locals_has_f64_slot(
                                     functionIr, instruction->instruction.operandExtra));
        case ZR_INSTRUCTION_OP_TO_UINT:
            return (TZrBool)(leftSlot == slot &&
                             backend_aot_c_scalar_locals_has_u64_slot(
                                     functionIr, instruction->instruction.operandExtra));
        case ZR_INSTRUCTION_OP_TO_BOOL:
            return (TZrBool)(leftSlot == slot &&
                             backend_aot_c_scalar_locals_has_bool_slot(
                                     functionIr, instruction->instruction.operandExtra));
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return (TZrBool)(instruction->instruction.operand.operand2[0] == (TZrInt32)slot &&
                             backend_aot_c_scalar_locals_has_u64_slot(
                                     functionIr, instruction->instruction.operandExtra));
        default:
            break;
    }

    return (TZrBool)(leftSlot == slot || rightSlot == slot);
}

static TZrBool backend_aot_c_scalar_locals_u64_consumer_reads_slot_for_live_value(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 instructionIndex,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (!backend_aot_c_scalar_locals_u64_consumer_reads_slot(functionIr, instruction, slot)) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (opcode == ZR_INSTRUCTION_OP_GET_STACK ||
        opcode == ZR_INSTRUCTION_OP_SET_STACK) {
        return backend_aot_c_scalar_stack_copy_source_can_use_local(
                functionIr, slot, instructionIndex, ZR_STATIC_C_TYPE_U64);
    }
    if (opcode == ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL) ||
        opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL)) {
        return backend_aot_c_scalar_locals_generic_equality_consumer_reads_slot_kind_for_live_value(
                functionIr,
                instruction,
                instructionIndex,
                slot,
                ZR_AOT_SCALAR_LOCAL_KIND_U64);
    }

    return ZR_TRUE;
}

static TZrBool backend_aot_c_scalar_locals_u64_consumer_mentions_slot(const TZrInstruction *instruction,
                                                                      TZrUInt32 slot) {
    EZrInstructionCode opcode;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];

    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return backend_aot_c_scalar_locals_generic_truthiness_consumer_mentions_slot(instruction, slot);
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
        case ZR_INSTRUCTION_ENUM(ADD):
            return (TZrBool)(leftSlot == slot || rightSlot == slot);
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_ADD_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_SUB_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_MUL_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_DIV_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_DIV_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_MOD_UNSIGNED_CONST:
        case ZR_INSTRUCTION_OP_MOD_UNSIGNED_CONST_PLAIN_DEST:
        case ZR_INSTRUCTION_OP_BITWISE_NOT:
        case ZR_INSTRUCTION_OP_SHIFT_LEFT:
        case ZR_INSTRUCTION_OP_SHIFT_LEFT_INT:
        case ZR_INSTRUCTION_OP_SHIFT_RIGHT:
        case ZR_INSTRUCTION_OP_SHIFT_RIGHT_INT:
        case ZR_INSTRUCTION_OP_BITWISE_SHIFT_LEFT:
        case ZR_INSTRUCTION_OP_BITWISE_SHIFT_RIGHT:
        case ZR_INSTRUCTION_OP_TO_INT_UNSIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT_UNSIGNED:
        case ZR_INSTRUCTION_OP_TO_BOOL:
        case ZR_INSTRUCTION_OP_TO_UINT:
            return (TZrBool)(leftSlot == slot);
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return (TZrBool)(instruction->instruction.operand.operand2[0] == (TZrInt32)slot);
        default:
            break;
    }

    return (TZrBool)(leftSlot == slot || rightSlot == slot);
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_stack_copy_generic_equality_consumer_kind(
        const TZrInstruction *instruction,
        TZrUInt32 slot,
        EZrAotScalarLocalKind candidateKind,
        const EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount) {
    EZrInstructionCode opcode;
    TZrUInt32 leftSlot;
    TZrUInt32 rightSlot;
    TZrUInt32 otherSlot;
    EZrAotScalarLocalKind copiedKind;
    EZrAotScalarLocalKind otherKind;

    if (instruction == ZR_NULL || slotKinds == ZR_NULL) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (opcode != ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL) &&
        opcode != ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    leftSlot = instruction->instruction.operand.operand1[0];
    rightSlot = instruction->instruction.operand.operand1[1];
    if (leftSlot >= slotCount ||
        rightSlot >= slotCount ||
        instruction->instruction.operandExtra >= slotCount ||
        (leftSlot != slot && rightSlot != slot)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    copiedKind = backend_aot_c_scalar_locals_single_primitive_kind(candidateKind);
    switch (copiedKind) {
        case ZR_AOT_SCALAR_LOCAL_KIND_BOOL:
        case ZR_AOT_SCALAR_LOCAL_KIND_I64:
        case ZR_AOT_SCALAR_LOCAL_KIND_U64:
        case ZR_AOT_SCALAR_LOCAL_KIND_F64:
            break;
        default:
            return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    otherSlot = leftSlot == slot ? rightSlot : leftSlot;
    otherKind = backend_aot_c_scalar_locals_single_primitive_kind(slotKinds[otherSlot]);
    switch (otherKind) {
        case ZR_AOT_SCALAR_LOCAL_KIND_BOOL:
        case ZR_AOT_SCALAR_LOCAL_KIND_I64:
        case ZR_AOT_SCALAR_LOCAL_KIND_U64:
        case ZR_AOT_SCALAR_LOCAL_KIND_F64:
            return copiedKind;
        default:
            return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }
}

static EZrAotScalarLocalKind backend_aot_c_scalar_locals_stack_copy_operand_consumer_kind(
        const TZrInstruction *instruction,
        TZrUInt32 slot,
        EZrAotScalarLocalKind candidateKind,
        const EZrAotScalarLocalKind *slotKinds,
        TZrUInt32 slotCount) {
    EZrInstructionCode opcode;
    EZrAotScalarLocalKind consumerKind;

    if (instruction == ZR_NULL ||
        !backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(instruction, slot)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_NONE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_OP_TO_BOOL:
        case ZR_INSTRUCTION_OP_TO_INT:
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_FLOAT:
            return candidateKind;
        case ZR_INSTRUCTION_OP_TO_INT_UNSIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT_UNSIGNED:
            return ZR_AOT_SCALAR_LOCAL_KIND_U64;
        case ZR_INSTRUCTION_OP_TO_UINT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT_SIGNED:
            return ZR_AOT_SCALAR_LOCAL_KIND_I64;
        case ZR_INSTRUCTION_OP_TO_INT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_UINT_FLOAT:
            return ZR_AOT_SCALAR_LOCAL_KIND_F64;
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_BOOL:
            return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
        default:
            break;
    }

    if (opcode == ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL) ||
        opcode == ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL)) {
        return backend_aot_c_scalar_locals_stack_copy_generic_equality_consumer_kind(
                instruction, slot, candidateKind, slotKinds, slotCount);
    }

    if (backend_aot_c_scalar_locals_instruction_is_signed_local_consumer(opcode) &&
        backend_aot_c_scalar_locals_signed_consumer_reads_slot(instruction, slot)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_I64;
    }

    if (backend_aot_c_scalar_locals_instruction_is_generic_numeric_i64_binary_opcode(opcode) &&
        (candidateKind & ZR_AOT_SCALAR_LOCAL_KIND_I64) != 0 &&
        (instruction->instruction.operand.operand1[0] == slot ||
         instruction->instruction.operand.operand1[1] == slot)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_I64;
    }

    /* Bitwise instructions take either integer kind, so they do not change a known one. */
    if ((candidateKind & ZR_AOT_SCALAR_LOCAL_KIND_I64) != 0 &&
        (candidateKind & ZR_AOT_SCALAR_LOCAL_KIND_U64) == 0 &&
        backend_aot_c_scalar_locals_instruction_is_i64_local_consumer(opcode) &&
        backend_aot_c_scalar_locals_i64_consumer_mentions_slot(instruction, slot)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_I64;
    }

    if (backend_aot_c_scalar_locals_instruction_is_generic_numeric_u64_binary_opcode(opcode) &&
        (candidateKind & ZR_AOT_SCALAR_LOCAL_KIND_U64) != 0 &&
        backend_aot_c_scalar_locals_u64_consumer_mentions_slot(instruction, slot)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_U64;
    }

    /* Only an instruction for unsigned operands proves the kind of a value that is not known to be unsigned. */
    if (!backend_aot_c_scalar_locals_instruction_is_generic_numeric_u64_binary_opcode(opcode) &&
        backend_aot_c_scalar_locals_instruction_is_u64_local_consumer(opcode) &&
        ((candidateKind & ZR_AOT_SCALAR_LOCAL_KIND_U64) != 0 ||
         !backend_aot_c_scalar_locals_instruction_is_i64_local_consumer(opcode)) &&
        backend_aot_c_scalar_locals_u64_consumer_mentions_slot(instruction, slot)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_U64;
    }

    if (backend_aot_c_scalar_locals_instruction_is_f64_local_consumer(opcode) &&
        backend_aot_c_scalar_locals_f64_consumer_mentions_slot(instruction, slot)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_F64;
    }

    if (backend_aot_c_scalar_locals_instruction_is_bool_local_consumer(opcode) &&
        backend_aot_c_scalar_locals_bool_consumer_mentions_slot(instruction, slot)) {
        return ZR_AOT_SCALAR_LOCAL_KIND_BOOL;
    }

    consumerKind = backend_aot_c_scalar_locals_kind_from_power_opcode(opcode);
    if (consumerKind != ZR_AOT_SCALAR_LOCAL_KIND_NONE) {
        return consumerKind;
    }

    return candidateKind;
}

/* These instructions store, throw or check the value of their first operand instead of writing a result there. */
static TZrBool backend_aot_c_scalar_locals_instruction_reads_extra_slot(const TZrInstruction *instruction,
                                                                        TZrUInt32 slot) {
    if (instruction->instruction.operandExtra != slot) {
        return ZR_FALSE;
    }
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(SET_CLOSURE):
        case ZR_INSTRUCTION_ENUM(SETUPVAL):
        case ZR_INSTRUCTION_ENUM(SET_MEMBER):
        case ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT):
        case ZR_INSTRUCTION_ENUM(SET_BY_INDEX):
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT):
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT_ITEMS):
        case ZR_INSTRUCTION_ENUM(META_SET):
        case ZR_INSTRUCTION_ENUM(SUPER_META_SET_CACHED):
        case ZR_INSTRUCTION_ENUM(SUPER_META_SET_STATIC_CACHED):
        case ZR_INSTRUCTION_ENUM(PROPERTY_REF_STORE):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NULL):
        case ZR_INSTRUCTION_ENUM(REQUIRE_NON_NULL):
        case ZR_INSTRUCTION_ENUM(MARK_TO_BE_CLOSED):
        case ZR_INSTRUCTION_ENUM(THROW):
        case ZR_INSTRUCTION_ENUM(SET_PENDING_RETURN):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(const TZrInstruction *instruction,
                                                                                TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }
    if (backend_aot_c_scalar_locals_instruction_reads_extra_slot(instruction, slot)) {
        return ZR_TRUE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (backend_aot_c_scalar_locals_instruction_is_signed_local_consumer(opcode)) {
        return backend_aot_c_scalar_locals_signed_consumer_reads_slot(instruction, slot);
    }
    if (backend_aot_c_scalar_locals_instruction_reads_call_argument_slot(instruction, slot)) {
        return ZR_TRUE;
    }

    switch (opcode) {
        case ZR_INSTRUCTION_OP_GET_CONSTANT:
        case ZR_INSTRUCTION_OP_RESET_STACK_NULL:
        case ZR_INSTRUCTION_OP_RESET_STACK_NULL2:
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):
        case ZR_INSTRUCTION_ENUM(JUMP):
            return ZR_FALSE;
        case ZR_INSTRUCTION_OP_FUNCTION_RETURN:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        case ZR_INSTRUCTION_OP_TO_BOOL:
        case ZR_INSTRUCTION_OP_TO_INT:
        case ZR_INSTRUCTION_OP_TO_INT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_INT_UNSIGNED:
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_UINT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_UINT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT:
        case ZR_INSTRUCTION_OP_TO_FLOAT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_BOOL:
        case ZR_INSTRUCTION_OP_NEG_SIGNED:
        case ZR_INSTRUCTION_OP_NEG_FLOAT:
        case ZR_INSTRUCTION_OP_BITWISE_NOT:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        default:
            break;
    }

    return (TZrBool)(instruction->instruction.operand.operand1[0] == slot ||
                     instruction->instruction.operand.operand1[1] == slot ||
                     instruction->instruction.operand.operand0[0] == slot ||
                     instruction->instruction.operand.operand0[1] == slot ||
                     instruction->instruction.operand.operand0[2] == slot ||
                     instruction->instruction.operand.operand2[0] == (TZrInt32)slot);
}

static TZrBool backend_aot_c_scalar_locals_instruction_resets_slot(const TZrInstruction *instruction,
                                                                   TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL):
            return (TZrBool)(instruction->instruction.operandExtra == slot);
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2):
            return (TZrBool)(instruction->instruction.operandExtra == slot ||
                             instruction->instruction.operand.operand1[0] == slot);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_instruction_overwrites_slot(const TZrInstruction *instruction,
                                                                       TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    if (backend_aot_c_scalar_locals_instruction_resets_slot(instruction, slot)) {
        return ZR_TRUE;
    }

    if (instruction->instruction.operandExtra != slot) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_OP_GET_CONSTANT:
        case ZR_INSTRUCTION_OP_TO_INT:
        case ZR_INSTRUCTION_OP_TO_INT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_INT_UNSIGNED:
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_UINT_SIGNED:
            return ZR_TRUE;
        default:
            break;
    }

    if (backend_aot_c_scalar_locals_instruction_is_signed_local_consumer(opcode) &&
        !backend_aot_c_scalar_locals_signed_consumer_reads_slot(instruction, slot)) {
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_u64_instruction_overwrites_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    if (backend_aot_c_scalar_locals_instruction_resets_slot(instruction, slot)) {
        return ZR_TRUE;
    }

    if (instruction->instruction.operandExtra != slot) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_OP_GET_CONSTANT:
            return ZR_TRUE;
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_UINT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_UINT_SIGNED:
            return ZR_TRUE;
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return backend_aot_c_scalar_locals_has_u64_slot(functionIr, slot);
        default:
            break;
    }

    if (backend_aot_c_scalar_locals_instruction_is_u64_local_consumer(opcode) &&
        !backend_aot_c_scalar_locals_u64_consumer_reads_slot(functionIr, instruction, slot)) {
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_i64_instruction_overwrites_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    if (backend_aot_c_scalar_locals_instruction_resets_slot(instruction, slot)) {
        return ZR_TRUE;
    }

    if (instruction->instruction.operandExtra != slot) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
            return ZR_FALSE;
        case ZR_INSTRUCTION_OP_GET_CONSTANT:
        case ZR_INSTRUCTION_OP_TO_INT:
        case ZR_INSTRUCTION_OP_TO_INT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_INT_UNSIGNED:
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_UINT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT:
        case ZR_INSTRUCTION_OP_TO_FLOAT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT_UNSIGNED:
            return ZR_TRUE;
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot);
        default:
            break;
    }

    if (backend_aot_c_scalar_locals_instruction_is_signed_local_consumer(opcode) &&
        !backend_aot_c_scalar_locals_signed_consumer_reads_slot(instruction, slot)) {
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_bool_instruction_overwrites_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    if (backend_aot_c_scalar_locals_instruction_resets_slot(instruction, slot)) {
        return ZR_TRUE;
    }

    if (instruction->instruction.operandExtra != slot) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            return ZR_FALSE;
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):
            return ZR_FALSE;
        case ZR_INSTRUCTION_OP_GET_CONSTANT:
            return ZR_TRUE;
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return backend_aot_c_scalar_locals_has_bool_slot(functionIr, slot);
        default:
            break;
    }

    if (backend_aot_c_scalar_locals_instruction_is_signed_local_consumer(opcode) &&
        !backend_aot_c_scalar_locals_signed_consumer_reads_slot(instruction, slot)) {
        return ZR_TRUE;
    }
    if (backend_aot_c_scalar_locals_instruction_is_u64_local_consumer(opcode) &&
        !backend_aot_c_scalar_locals_u64_consumer_reads_slot(functionIr, instruction, slot)) {
        return ZR_TRUE;
    }
    if (backend_aot_c_scalar_locals_instruction_is_f64_local_consumer(opcode) &&
        !backend_aot_c_scalar_locals_f64_consumer_reads_slot(functionIr, instruction, slot)) {
        return ZR_TRUE;
    }
    if (backend_aot_c_scalar_locals_instruction_is_bool_local_consumer(opcode) &&
        !backend_aot_c_scalar_locals_bool_consumer_reads_slot(functionIr, instruction, slot)) {
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_f64_instruction_overwrites_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    if (backend_aot_c_scalar_locals_instruction_resets_slot(instruction, slot)) {
        return ZR_TRUE;
    }

    if (instruction->instruction.operandExtra != slot) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_OP_GET_CONSTANT:
        case ZR_INSTRUCTION_OP_TO_FLOAT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT_UNSIGNED:
            return ZR_TRUE;
        case ZR_INSTRUCTION_OP_TO_FLOAT:
            return (TZrBool)(instruction->instruction.operand.operand1[0] != slot);
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return backend_aot_c_scalar_locals_has_f64_slot(functionIr, slot);
        default:
            break;
    }

    if (backend_aot_c_scalar_locals_instruction_is_f64_local_consumer(opcode) &&
        !backend_aot_c_scalar_locals_f64_consumer_reads_slot(functionIr, instruction, slot)) {
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_result_local_consumer(
        EZrAotScalarLocalKind expectedKind,
        EZrInstructionCode opcode) {
    switch (expectedKind) {
        case ZR_AOT_SCALAR_LOCAL_KIND_BOOL:
            return backend_aot_c_scalar_locals_instruction_is_bool_local_consumer(opcode);
        case ZR_AOT_SCALAR_LOCAL_KIND_F64:
            return backend_aot_c_scalar_locals_instruction_is_f64_local_consumer(opcode);
        case ZR_AOT_SCALAR_LOCAL_KIND_I64:
            return backend_aot_c_scalar_locals_instruction_is_i64_local_consumer(opcode);
        case ZR_AOT_SCALAR_LOCAL_KIND_U64:
            return backend_aot_c_scalar_locals_instruction_is_u64_local_consumer(opcode);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_result_consumer_reads_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 instructionIndex,
        TZrUInt32 slot,
        EZrAotScalarLocalKind expectedKind) {
    switch (expectedKind) {
        case ZR_AOT_SCALAR_LOCAL_KIND_BOOL:
            return backend_aot_c_scalar_locals_bool_consumer_reads_slot_for_live_value(
                    functionIr, instruction, instructionIndex, slot);
        case ZR_AOT_SCALAR_LOCAL_KIND_F64:
            return backend_aot_c_scalar_locals_f64_consumer_reads_slot_for_live_value(
                    functionIr, instruction, instructionIndex, slot);
        case ZR_AOT_SCALAR_LOCAL_KIND_I64:
            return backend_aot_c_scalar_locals_i64_consumer_reads_slot(functionIr, instruction, instructionIndex, slot);
        case ZR_AOT_SCALAR_LOCAL_KIND_U64:
            return backend_aot_c_scalar_locals_u64_consumer_reads_slot_for_live_value(
                    functionIr, instruction, instructionIndex, slot);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_instruction_is_any_local_consumer(EZrInstructionCode opcode) {
    return (TZrBool)(backend_aot_c_scalar_locals_instruction_is_bool_local_consumer(opcode) ||
                     backend_aot_c_scalar_locals_instruction_is_f64_local_consumer(opcode) ||
                     backend_aot_c_scalar_locals_instruction_is_i64_local_consumer(opcode) ||
                     backend_aot_c_scalar_locals_instruction_is_u64_local_consumer(opcode));
}

static TZrBool backend_aot_c_scalar_locals_any_local_consumer_mentions_slot(
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    return (TZrBool)((backend_aot_c_scalar_locals_instruction_is_bool_local_consumer(opcode) &&
                      backend_aot_c_scalar_locals_bool_consumer_mentions_slot(instruction, slot)) ||
                     (backend_aot_c_scalar_locals_instruction_is_f64_local_consumer(opcode) &&
                      backend_aot_c_scalar_locals_f64_consumer_mentions_slot(instruction, slot)) ||
                     (backend_aot_c_scalar_locals_instruction_is_i64_local_consumer(opcode) &&
                      backend_aot_c_scalar_locals_i64_consumer_mentions_slot(instruction, slot)) ||
                     (backend_aot_c_scalar_locals_instruction_is_u64_local_consumer(opcode) &&
                      backend_aot_c_scalar_locals_u64_consumer_mentions_slot(instruction, slot)));
}

static TZrBool backend_aot_c_scalar_locals_result_consumer_mentions_slot(
        const TZrInstruction *instruction,
        TZrUInt32 slot,
        EZrAotScalarLocalKind expectedKind) {
    switch (expectedKind) {
        case ZR_AOT_SCALAR_LOCAL_KIND_BOOL:
            return backend_aot_c_scalar_locals_bool_consumer_mentions_slot(instruction, slot);
        case ZR_AOT_SCALAR_LOCAL_KIND_F64:
            return backend_aot_c_scalar_locals_f64_consumer_mentions_slot(instruction, slot);
        case ZR_AOT_SCALAR_LOCAL_KIND_I64:
            return backend_aot_c_scalar_locals_i64_consumer_mentions_slot(instruction, slot);
        case ZR_AOT_SCALAR_LOCAL_KIND_U64:
            return backend_aot_c_scalar_locals_u64_consumer_mentions_slot(instruction, slot);
        default:
            return ZR_FALSE;
    }
}

static TZrBool backend_aot_c_scalar_locals_result_instruction_overwrites_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot,
        EZrAotScalarLocalKind expectedKind) {
    switch (expectedKind) {
        case ZR_AOT_SCALAR_LOCAL_KIND_BOOL:
            return backend_aot_c_scalar_locals_bool_instruction_overwrites_slot(functionIr, instruction, slot);
        case ZR_AOT_SCALAR_LOCAL_KIND_F64:
            return backend_aot_c_scalar_locals_f64_instruction_overwrites_slot(functionIr, instruction, slot);
        case ZR_AOT_SCALAR_LOCAL_KIND_I64:
            return backend_aot_c_scalar_locals_i64_instruction_overwrites_slot(functionIr, instruction, slot);
        case ZR_AOT_SCALAR_LOCAL_KIND_U64:
            return backend_aot_c_scalar_locals_u64_instruction_overwrites_slot(functionIr, instruction, slot);
        default:
            return ZR_FALSE;
    }
}

/* The emitter reads a captured slot from its value slot, and may then read the
 * other operands from theirs. */
static TZrBool backend_aot_c_scalar_locals_instruction_uses_captured_slot(
        const SZrFunction *function,
        const TZrInstruction *instruction) {
    if (function == ZR_NULL || instruction == ZR_NULL || function->childFunctionList == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 childIndex = 0u; childIndex < function->childFunctionLength; childIndex++) {
        const SZrFunction *child = &function->childFunctionList[childIndex];

        if (child->closureValueList == ZR_NULL) {
            continue;
        }
        for (TZrUInt32 index = 0u; index < child->closureValueLength; index++) {
            const SZrFunctionClosureVariable *capture = &child->closureValueList[index];

            if (capture->inStack &&
                (instruction->instruction.operandExtra == capture->index ||
                 backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(
                         instruction, capture->index))) {
                return ZR_TRUE;
            }
        }
    }

    return ZR_FALSE;
}

static TZrBool backend_aot_c_scalar_locals_result_scan_live_value_block(
        const SZrAotExecIrFunction *functionIr,
        const SZrFunction *function,
        TZrUInt32 slot,
        TZrUInt32 firstInstructionIndex,
        TZrUInt32 endInstructionIndex,
        EZrAotScalarLocalKind expectedKind,
        TZrBool *outValueStillLive) {
    TZrUInt32 instructionIndex;

    if (functionIr == ZR_NULL ||
        function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        outValueStillLive == ZR_NULL ||
        firstInstructionIndex > endInstructionIndex ||
        endInstructionIndex > function->instructionsLength) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < endInstructionIndex; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if (opcode == ZR_INSTRUCTION_OP_FUNCTION_RETURN) {
            if (instruction->instruction.operand.operand1[0] == slot) {
                if (backend_aot_c_scalar_locals_can_return_kind_local(
                            functionIr, slot, instructionIndex, expectedKind, ZR_FALSE)) {
                    *outValueStillLive = ZR_FALSE;
                    return ZR_TRUE;
                }
                return ZR_FALSE;
            }
            continue;
        }

        if (backend_aot_c_scalar_locals_result_consumer_mentions_slot(instruction, slot, expectedKind) &&
            backend_aot_c_scalar_locals_instruction_uses_captured_slot(function, instruction)) {
            return ZR_FALSE;
        }

        if (backend_aot_c_scalar_locals_instruction_is_result_local_consumer(expectedKind, opcode)) {
            TZrBool readsSlot = backend_aot_c_scalar_locals_result_consumer_reads_slot(
                    functionIr, instruction, instructionIndex, slot, expectedKind);

            /* Where only some paths set the local, the reader takes the value slot. */
            if (readsSlot && !backend_aot_c_scalar_locals_primitive_slot_kind_written_before(
                                     functionIr, slot, instructionIndex, expectedKind)) {
                return ZR_FALSE;
            }

            if (readsSlot && backend_aot_c_scalar_locals_result_instruction_overwrites_slot(
                                     functionIr, instruction, slot, expectedKind)) {
                *outValueStillLive = ZR_FALSE;
                return ZR_TRUE;
            }

            if (readsSlot) {
                continue;
            }

            if (backend_aot_c_scalar_locals_result_instruction_overwrites_slot(
                        functionIr, instruction, slot, expectedKind)) {
                *outValueStillLive = ZR_FALSE;
                return ZR_TRUE;
            }

            if (!backend_aot_c_scalar_locals_result_consumer_mentions_slot(instruction, slot, expectedKind)) {
                continue;
            }

            return ZR_FALSE;
        }

        if (backend_aot_c_scalar_locals_result_instruction_overwrites_slot(
                    functionIr, instruction, slot, expectedKind)) {
            *outValueStillLive = ZR_FALSE;
            return ZR_TRUE;
        }

        if (backend_aot_c_scalar_locals_instruction_overwrites_slot_as_any_scalar(functionIr, instruction, slot)) {
            *outValueStillLive = ZR_FALSE;
            return ZR_TRUE;
        }

        if (backend_aot_c_scalar_locals_instruction_is_any_local_consumer(opcode)) {
            if (!backend_aot_c_scalar_locals_any_local_consumer_mentions_slot(instruction, slot)) {
                continue;
            }
            return ZR_FALSE;
        }

        if (backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(instruction, slot)) {
            return ZR_FALSE;
        }
    }

    *outValueStillLive = ZR_TRUE;
    return ZR_TRUE;
}

static TZrBool backend_aot_c_scalar_locals_constant_can_skip_value_slot_kind(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 slot,
        TZrUInt32 execInstructionIndex,
        EZrAotScalarLocalKind expectedKind) {
    const SZrFunction *function;
    TZrUInt32 blockStart;
    TZrUInt32 blockEnd;
    TZrUInt32 instructionIndex;

    if (functionIr == ZR_NULL ||
        functionIr->function == ZR_NULL ||
        !backend_aot_c_scalar_locals_has_slot_kind(functionIr, slot, expectedKind) ||
        !backend_aot_c_scalar_locals_find_exec_block_bounds(functionIr, execInstructionIndex, &blockStart, &blockEnd)) {
        return ZR_FALSE;
    }

    (void)blockStart;
    function = functionIr->function;
    if (backend_aot_c_scalar_locals_function_exports_slot(function, slot) ||
        function->instructionsList == ZR_NULL ||
        execInstructionIndex >= function->instructionsLength ||
        blockEnd > function->instructionsLength) {
        return ZR_FALSE;
    }

    /* A staged argument can still own a reference when the slot is reused.
     * Keep the releasing overwrite, including on a loop back edge. */
    for (instructionIndex = 0u; instructionIndex < function->instructionsLength; instructionIndex++) {
        if (backend_aot_c_scalar_locals_instruction_reads_call_argument_slot(
                    &function->instructionsList[instructionIndex], slot)) {
            return ZR_FALSE;
        }
    }

    for (instructionIndex = execInstructionIndex + 1u; instructionIndex < blockEnd; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;

        if (opcode == ZR_INSTRUCTION_OP_FUNCTION_RETURN && instruction->instruction.operand.operand1[0] == slot) {
            return backend_aot_c_scalar_locals_can_return_kind_local(
                    functionIr, slot, instructionIndex, expectedKind, ZR_FALSE);
        }

        if (backend_aot_c_scalar_locals_result_consumer_mentions_slot(instruction, slot, expectedKind) &&
            backend_aot_c_scalar_locals_instruction_uses_captured_slot(function, instruction)) {
            return ZR_FALSE;
        }

        if (backend_aot_c_scalar_locals_instruction_is_result_local_consumer(expectedKind, opcode)) {
            TZrBool readsSlot = backend_aot_c_scalar_locals_result_consumer_reads_slot(
                    functionIr, instruction, instructionIndex, slot, expectedKind);

            /* Where only some paths set the local, the reader takes the value slot. */
            if (readsSlot && !backend_aot_c_scalar_locals_primitive_slot_kind_written_before(
                                     functionIr, slot, instructionIndex, expectedKind)) {
                return ZR_FALSE;
            }

            if (readsSlot && backend_aot_c_scalar_locals_result_instruction_overwrites_slot(
                                     functionIr, instruction, slot, expectedKind)) {
                return ZR_TRUE;
            }

            if (readsSlot) {
                continue;
            }

            if (backend_aot_c_scalar_locals_result_instruction_overwrites_slot(
                        functionIr, instruction, slot, expectedKind)) {
                return ZR_TRUE;
            }

            if (!backend_aot_c_scalar_locals_result_consumer_mentions_slot(instruction, slot, expectedKind)) {
                continue;
            }

            return ZR_FALSE;
        }

        if (backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(instruction, slot)) {
            if (backend_aot_c_scalar_locals_instruction_is_any_local_consumer(opcode) &&
                !backend_aot_c_scalar_locals_any_local_consumer_mentions_slot(instruction, slot)) {
                continue;
            }
            return ZR_FALSE;
        }

        if (backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot)) {
            return ZR_TRUE;
        }
    }

    if (blockEnd >= function->instructionsLength) {
        return ZR_TRUE;
    }

    return backend_aot_c_scalar_locals_result_can_skip_value_slot_kind(
            functionIr, slot, execInstructionIndex, expectedKind);
}

static TZrBool backend_aot_c_scalar_locals_result_can_skip_value_slot_kind(
        const SZrAotExecIrFunction *functionIr,
        TZrUInt32 slot,
        TZrUInt32 execInstructionIndex,
        EZrAotScalarLocalKind expectedKind) {
    const SZrFunction *function;
    TZrBool *queuedBlocks;
    TZrBool *visitedBlocks;
    TZrUInt32 *workQueue;
    TZrUInt32 queueRead;
    TZrUInt32 queueWrite;
    TZrUInt32 blockIndex;
    TZrUInt32 blockStart;
    TZrUInt32 blockEnd;
    TZrBool valueStillLive;
    TZrBool result;

    if (functionIr == ZR_NULL ||
        functionIr->function == ZR_NULL ||
        !backend_aot_c_scalar_locals_has_slot_kind(functionIr, slot, expectedKind) ||
        !backend_aot_c_scalar_locals_find_exec_block_index_and_bounds(
                functionIr, execInstructionIndex, &blockIndex, &blockStart, &blockEnd)) {
        return ZR_FALSE;
    }

    function = functionIr->function;
    if (backend_aot_c_scalar_locals_function_exports_slot(function, slot) ||
        function->instructionsList == ZR_NULL ||
        execInstructionIndex >= function->instructionsLength ||
        blockEnd > function->instructionsLength ||
        functionIr->basicBlocks == ZR_NULL ||
        functionIr->basicBlockCount == 0u ||
        blockIndex >= functionIr->basicBlockCount) {
        return ZR_FALSE;
    }

    queuedBlocks = (TZrBool *)calloc((size_t)functionIr->basicBlockCount, sizeof(TZrBool));
    visitedBlocks = (TZrBool *)calloc((size_t)functionIr->basicBlockCount, sizeof(TZrBool));
    workQueue = (TZrUInt32 *)calloc((size_t)functionIr->basicBlockCount, sizeof(TZrUInt32));
    if (queuedBlocks == ZR_NULL || visitedBlocks == ZR_NULL || workQueue == ZR_NULL) {
        free(queuedBlocks);
        free(visitedBlocks);
        free(workQueue);
        return ZR_FALSE;
    }

    /* 先扫当前块的后缀，再沿所有可达后继排除值槽读取。 */
    result = backend_aot_c_scalar_locals_result_scan_live_value_block(functionIr,
                                                                     function,
                                                                     slot,
                                                                     execInstructionIndex + 1u,
                                                                     blockEnd,
                                                                     expectedKind,
                                                                     &valueStillLive);
    if (!result || !valueStillLive) {
        free(queuedBlocks);
        free(visitedBlocks);
        free(workQueue);
        return result;
    }

    queueRead = 0u;
    queueWrite = 0u;
    {
        const SZrAotExecIrBasicBlock *block = &functionIr->basicBlocks[blockIndex];
        TZrUInt32 successorIndex;
        for (successorIndex = 0u; successorIndex < block->successorCount; successorIndex++) {
            TZrUInt32 successorBlockIndex = block->successorBlockIndices[successorIndex];
            if (successorBlockIndex < functionIr->basicBlockCount && !queuedBlocks[successorBlockIndex]) {
                queuedBlocks[successorBlockIndex] = ZR_TRUE;
                workQueue[queueWrite++] = successorBlockIndex;
            }
        }
    }

    while (queueRead < queueWrite) {
        const SZrAotExecIrBasicBlock *block;
        TZrUInt32 successorIndex;
        TZrUInt32 activeBlockIndex = workQueue[queueRead++];

        if (activeBlockIndex >= functionIr->basicBlockCount || visitedBlocks[activeBlockIndex]) {
            continue;
        }

        visitedBlocks[activeBlockIndex] = ZR_TRUE;
        block = &functionIr->basicBlocks[activeBlockIndex];
        result = backend_aot_c_scalar_locals_result_scan_live_value_block(
                functionIr,
                function,
                slot,
                block->firstExecInstructionIndex,
                block->firstExecInstructionIndex + block->instructionCount,
                expectedKind,
                &valueStillLive);
        if (!result) {
            break;
        }

        if (!valueStillLive) {
            continue;
        }

        for (successorIndex = 0u; successorIndex < block->successorCount; successorIndex++) {
            TZrUInt32 successorBlockIndex = block->successorBlockIndices[successorIndex];
            if (successorBlockIndex < functionIr->basicBlockCount && !queuedBlocks[successorBlockIndex]) {
                queuedBlocks[successorBlockIndex] = ZR_TRUE;
                workQueue[queueWrite++] = successorBlockIndex;
            }
        }
    }

    free(queuedBlocks);
    free(visitedBlocks);
    free(workQueue);
    return result;
}

TZrBool backend_aot_c_scalar_locals_bool_constant_can_skip_value_slot(const SZrAotExecIrFunction *functionIr,
                                                                      TZrUInt32 slot,
                                                                      TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_constant_can_skip_value_slot_kind(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
}

TZrBool backend_aot_c_scalar_locals_i64_constant_can_skip_value_slot(const SZrAotExecIrFunction *functionIr,
                                                                     TZrUInt32 slot,
                                                                     TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_constant_can_skip_value_slot_kind(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_I64);
}

TZrBool backend_aot_c_scalar_locals_u64_constant_can_skip_value_slot(const SZrAotExecIrFunction *functionIr,
                                                                     TZrUInt32 slot,
                                                                     TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_constant_can_skip_value_slot_kind(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_U64);
}

TZrBool backend_aot_c_scalar_locals_f64_constant_can_skip_value_slot(const SZrAotExecIrFunction *functionIr,
                                                                     TZrUInt32 slot,
                                                                     TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_constant_can_skip_value_slot_kind(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_F64);
}

TZrBool backend_aot_c_scalar_locals_u64_result_can_skip_value_slot(const SZrAotExecIrFunction *functionIr,
                                                                   TZrUInt32 slot,
                                                                   TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_result_can_skip_value_slot_kind(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_U64);
}

TZrBool backend_aot_c_scalar_locals_i64_result_can_skip_value_slot(const SZrAotExecIrFunction *functionIr,
                                                                   TZrUInt32 slot,
                                                                   TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_result_can_skip_value_slot_kind(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_I64);
}

TZrBool backend_aot_c_scalar_locals_f64_result_can_skip_value_slot(const SZrAotExecIrFunction *functionIr,
                                                                   TZrUInt32 slot,
                                                                   TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_result_can_skip_value_slot_kind(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_F64);
}

TZrBool backend_aot_c_scalar_locals_bool_result_can_skip_value_slot(const SZrAotExecIrFunction *functionIr,
                                                                    TZrUInt32 slot,
                                                                    TZrUInt32 execInstructionIndex) {
    return backend_aot_c_scalar_locals_result_can_skip_value_slot_kind(
            functionIr, slot, execInstructionIndex, ZR_AOT_SCALAR_LOCAL_KIND_BOOL);
}

static TZrBool backend_aot_c_scalar_locals_instruction_mentions_slot_as_source_operand(
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }
    if (backend_aot_c_scalar_locals_instruction_reads_extra_slot(instruction, slot)) {
        return ZR_TRUE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (backend_aot_c_scalar_locals_instruction_is_signed_local_consumer(opcode)) {
        return backend_aot_c_scalar_locals_signed_consumer_reads_slot(instruction, slot);
    }
    if (backend_aot_c_scalar_locals_instruction_reads_call_argument_slot(instruction, slot)) {
        return ZR_TRUE;
    }

    switch (opcode) {
        case ZR_INSTRUCTION_OP_GET_CONSTANT:
        case ZR_INSTRUCTION_OP_RESET_STACK_NULL:
        case ZR_INSTRUCTION_OP_RESET_STACK_NULL2:
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):
        case ZR_INSTRUCTION_ENUM(JUMP):
            return ZR_FALSE;
        case ZR_INSTRUCTION_OP_FUNCTION_RETURN:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        case ZR_INSTRUCTION_OP_TO_BOOL:
        case ZR_INSTRUCTION_OP_TO_INT:
        case ZR_INSTRUCTION_OP_TO_INT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_INT_UNSIGNED:
        case ZR_INSTRUCTION_OP_TO_UINT:
        case ZR_INSTRUCTION_OP_TO_UINT_FLOAT:
        case ZR_INSTRUCTION_OP_TO_UINT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT:
        case ZR_INSTRUCTION_OP_TO_FLOAT_SIGNED:
        case ZR_INSTRUCTION_OP_TO_FLOAT_UNSIGNED:
        case ZR_INSTRUCTION_OP_LOGICAL_NOT_BOOL:
        case ZR_INSTRUCTION_OP_NEG_SIGNED:
        case ZR_INSTRUCTION_OP_NEG_FLOAT:
        case ZR_INSTRUCTION_OP_BITWISE_NOT:
            return (TZrBool)(instruction->instruction.operand.operand1[0] == slot);
        case ZR_INSTRUCTION_OP_GET_STACK:
        case ZR_INSTRUCTION_OP_SET_STACK:
            return (TZrBool)(instruction->instruction.operand.operand2[0] == (TZrInt32)slot);
        default:
            break;
    }

    return (TZrBool)(instruction->instruction.operand.operand1[0] == slot ||
                     instruction->instruction.operand.operand1[1] == slot ||
                     instruction->instruction.operand.operand0[0] == slot ||
                     instruction->instruction.operand.operand0[1] == slot ||
                     instruction->instruction.operand.operand0[2] == slot ||
                     instruction->instruction.operand.operand2[0] == (TZrInt32)slot);
}

static TZrBool backend_aot_c_scalar_locals_instruction_reads_slot_as_any_local(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 instructionIndex,
        TZrUInt32 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    if (!backend_aot_c_scalar_locals_instruction_is_any_local_consumer(opcode)) {
        return ZR_FALSE;
    }

    return (TZrBool)((backend_aot_c_scalar_locals_instruction_is_i64_local_consumer(opcode) &&
                     backend_aot_c_scalar_locals_i64_consumer_reads_slot(
                             functionIr, instruction, instructionIndex, slot)) ||
                     (backend_aot_c_scalar_locals_instruction_is_u64_local_consumer(opcode) &&
                      backend_aot_c_scalar_locals_u64_consumer_reads_slot_for_live_value(
                              functionIr, instruction, instructionIndex, slot)) ||
                     (backend_aot_c_scalar_locals_instruction_is_f64_local_consumer(opcode) &&
                      backend_aot_c_scalar_locals_f64_consumer_reads_slot_for_live_value(
                              functionIr, instruction, instructionIndex, slot)) ||
                     (backend_aot_c_scalar_locals_instruction_is_bool_local_consumer(opcode) &&
                      backend_aot_c_scalar_locals_bool_consumer_reads_slot_for_live_value(
                              functionIr, instruction, instructionIndex, slot)));
}

static TZrBool backend_aot_c_scalar_locals_instruction_overwrites_slot_as_any_scalar(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 slot) {
    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    return (TZrBool)(backend_aot_c_scalar_locals_i64_instruction_overwrites_slot(functionIr, instruction, slot) ||
                     backend_aot_c_scalar_locals_u64_instruction_overwrites_slot(functionIr, instruction, slot) ||
                     backend_aot_c_scalar_locals_f64_instruction_overwrites_slot(functionIr, instruction, slot) ||
                     backend_aot_c_scalar_locals_bool_instruction_overwrites_slot(functionIr, instruction, slot) ||
                     backend_aot_c_scalar_locals_instruction_overwrites_slot(instruction, slot));
}

static TZrBool backend_aot_c_scalar_locals_reset_scan_dead_slot_block(
        const SZrAotExecIrFunction *functionIr,
        const SZrFunction *function,
        TZrUInt32 slot,
        TZrUInt32 firstInstructionIndex,
        TZrUInt32 endInstructionIndex,
        TZrBool *outResetStillLive) {
    TZrUInt32 instructionIndex;

    if (functionIr == ZR_NULL ||
        function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        outResetStillLive == ZR_NULL ||
        firstInstructionIndex > endInstructionIndex ||
        endInstructionIndex > function->instructionsLength) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < endInstructionIndex; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];

        if (backend_aot_c_scalar_locals_instruction_reads_slot_as_any_local(
                    functionIr, instruction, instructionIndex, slot) ||
            backend_aot_c_scalar_locals_instruction_mentions_slot_as_source_operand(instruction, slot)) {
            return ZR_FALSE;
        }

        if (backend_aot_c_scalar_locals_instruction_overwrites_slot_as_any_scalar(
                    functionIr, instruction, slot)) {
            *outResetStillLive = ZR_FALSE;
            return ZR_TRUE;
        }

        if (backend_aot_c_scalar_locals_any_local_consumer_mentions_slot(instruction, slot) ||
            backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(instruction, slot)) {
            return ZR_FALSE;
        }
    }

    *outResetStillLive = ZR_TRUE;
    return ZR_TRUE;
}

static TZrBool backend_aot_c_scalar_locals_has_any_scalar_slot(const SZrAotExecIrFunction *functionIr,
                                                               TZrUInt32 slot) {
    return (TZrBool)(backend_aot_c_scalar_locals_has_i64_slot(functionIr, slot) ||
                     backend_aot_c_scalar_locals_has_u64_slot(functionIr, slot) ||
                     backend_aot_c_scalar_locals_has_f64_slot(functionIr, slot) ||
                     backend_aot_c_scalar_locals_has_bool_slot(functionIr, slot));
}

static TZrBool backend_aot_c_scalar_locals_reset_pair_scan_live_slot(
        const SZrAotExecIrFunction *functionIr,
        const TZrInstruction *instruction,
        TZrUInt32 instructionIndex,
        TZrUInt32 slot,
        TZrUInt32 liveBit,
        TZrUInt32 *inOutLiveMask) {
    if (inOutLiveMask == ZR_NULL || ((*inOutLiveMask & liveBit) == 0u)) {
        return ZR_TRUE;
    }

    if (backend_aot_c_scalar_locals_instruction_reads_slot_as_any_local(
                functionIr, instruction, instructionIndex, slot) ||
        backend_aot_c_scalar_locals_instruction_mentions_slot_as_source_operand(instruction, slot)) {
        return ZR_FALSE;
    }

    if (backend_aot_c_scalar_locals_instruction_overwrites_slot_as_any_scalar(
                functionIr, instruction, slot)) {
        *inOutLiveMask &= ~liveBit;
        return ZR_TRUE;
    }

    if (backend_aot_c_scalar_locals_any_local_consumer_mentions_slot(instruction, slot) ||
        backend_aot_c_scalar_locals_instruction_mentions_slot_as_operand(instruction, slot)) {
        return ZR_FALSE;
    }

    return ZR_TRUE;
}

static TZrBool backend_aot_c_scalar_locals_reset_scan_dead_slot_pair_block(
        const SZrAotExecIrFunction *functionIr,
        const SZrFunction *function,
        TZrUInt32 firstSlot,
        TZrUInt32 secondSlot,
        TZrUInt32 firstInstructionIndex,
        TZrUInt32 endInstructionIndex,
        TZrUInt32 *inOutLiveMask) {
    TZrUInt32 instructionIndex;

    if (functionIr == ZR_NULL ||
        function == ZR_NULL ||
        function->instructionsList == ZR_NULL ||
        inOutLiveMask == ZR_NULL ||
        firstInstructionIndex > endInstructionIndex ||
        endInstructionIndex > function->instructionsLength) {
        return ZR_FALSE;
    }

    for (instructionIndex = firstInstructionIndex; instructionIndex < endInstructionIndex; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];

        if (!backend_aot_c_scalar_locals_reset_pair_scan_live_slot(
                    functionIr, instruction, instructionIndex, firstSlot, 1u, inOutLiveMask) ||
            !backend_aot_c_scalar_locals_reset_pair_scan_live_slot(
                    functionIr, instruction, instructionIndex, secondSlot, 2u, inOutLiveMask)) {
            return ZR_FALSE;
        }

        if (*inOutLiveMask == 0u) {
            return ZR_TRUE;
        }
    }

    return ZR_TRUE;
}

TZrBool backend_aot_c_scalar_locals_reset2_can_skip_value_slots(const SZrAotExecIrFunction *functionIr,
                                                                TZrUInt32 firstSlot,
                                                                TZrUInt32 secondSlot,
                                                                TZrUInt32 execInstructionIndex) {
    const SZrFunction *function;
    TZrBool *queuedStates;
    TZrBool *visitedStates;
    TZrUInt32 *blockQueue;
    TZrUInt32 *liveMaskQueue;
    size_t stateCount;
    TZrUInt32 queueRead;
    TZrUInt32 queueWrite;
    TZrUInt32 blockIndex;
    TZrUInt32 blockStart;
    TZrUInt32 blockEnd;
    TZrUInt32 liveMask;
    TZrBool result;

    if (firstSlot == secondSlot) {
        return backend_aot_c_scalar_locals_reset_can_skip_value_slot(
                functionIr, firstSlot, execInstructionIndex);
    }

    if (functionIr == ZR_NULL || functionIr->function == ZR_NULL) {
        return ZR_FALSE;
    }

    function = functionIr->function;
    if (function->exceptionHandlerCount > 0 ||
        backend_aot_c_scalar_locals_function_exports_slot(function, firstSlot) ||
        backend_aot_c_scalar_locals_function_exports_slot(function, secondSlot) ||
        function->instructionsList == ZR_NULL ||
        execInstructionIndex >= function->instructionsLength ||
        functionIr->basicBlocks == ZR_NULL ||
        functionIr->basicBlockCount == 0u ||
        !backend_aot_c_scalar_locals_has_any_scalar_slot(functionIr, firstSlot) ||
        !backend_aot_c_scalar_locals_has_any_scalar_slot(functionIr, secondSlot) ||
        !backend_aot_c_scalar_locals_find_exec_block_index_and_bounds(
                functionIr, execInstructionIndex, &blockIndex, &blockStart, &blockEnd) ||
        blockIndex >= functionIr->basicBlockCount ||
        blockEnd > function->instructionsLength) {
        return ZR_FALSE;
    }

    (void)blockStart;

    /* 两个复位槽独立存活，后继遍历以块和存活掩码共同去重。 */
    liveMask = 3u;
    result = backend_aot_c_scalar_locals_reset_scan_dead_slot_pair_block(
            functionIr,
            function,
            firstSlot,
            secondSlot,
            execInstructionIndex + 1u,
            blockEnd,
            &liveMask);
    if (!result || liveMask == 0u) {
        return result;
    }

    stateCount = (size_t)functionIr->basicBlockCount * 4u;
    queuedStates = (TZrBool *)calloc(stateCount, sizeof(TZrBool));
    visitedStates = (TZrBool *)calloc(stateCount, sizeof(TZrBool));
    blockQueue = (TZrUInt32 *)calloc(stateCount, sizeof(TZrUInt32));
    liveMaskQueue = (TZrUInt32 *)calloc(stateCount, sizeof(TZrUInt32));
    if (queuedStates == ZR_NULL ||
        visitedStates == ZR_NULL ||
        blockQueue == ZR_NULL ||
        liveMaskQueue == ZR_NULL) {
        free(queuedStates);
        free(visitedStates);
        free(blockQueue);
        free(liveMaskQueue);
        return ZR_FALSE;
    }

    queueRead = 0u;
    queueWrite = 0u;
    {
        const SZrAotExecIrBasicBlock *block = &functionIr->basicBlocks[blockIndex];
        TZrUInt32 successorIndex;
        for (successorIndex = 0u; successorIndex < block->successorCount; successorIndex++) {
            TZrUInt32 successorBlockIndex = block->successorBlockIndices[successorIndex];
            size_t stateIndex = (size_t)successorBlockIndex * 4u + liveMask;
            if (successorBlockIndex < functionIr->basicBlockCount && !queuedStates[stateIndex]) {
                queuedStates[stateIndex] = ZR_TRUE;
                blockQueue[queueWrite] = successorBlockIndex;
                liveMaskQueue[queueWrite] = liveMask;
                queueWrite++;
            }
        }
    }

    while (queueRead < queueWrite) {
        const SZrAotExecIrBasicBlock *block;
        TZrUInt32 successorIndex;
        TZrUInt32 activeBlockIndex = blockQueue[queueRead];
        TZrUInt32 activeLiveMask = liveMaskQueue[queueRead];
        size_t activeStateIndex = (size_t)activeBlockIndex * 4u + activeLiveMask;
        queueRead++;

        if (activeBlockIndex >= functionIr->basicBlockCount ||
            activeLiveMask == 0u ||
            visitedStates[activeStateIndex]) {
            continue;
        }

        visitedStates[activeStateIndex] = ZR_TRUE;
        block = &functionIr->basicBlocks[activeBlockIndex];
        if (block->firstExecInstructionIndex + block->instructionCount > function->instructionsLength) {
            result = ZR_FALSE;
            break;
        }

        result = backend_aot_c_scalar_locals_reset_scan_dead_slot_pair_block(
                functionIr,
                function,
                firstSlot,
                secondSlot,
                block->firstExecInstructionIndex,
                block->firstExecInstructionIndex + block->instructionCount,
                &activeLiveMask);
        if (!result) {
            break;
        }

        if (activeLiveMask == 0u) {
            continue;
        }

        for (successorIndex = 0u; successorIndex < block->successorCount; successorIndex++) {
            TZrUInt32 successorBlockIndex = block->successorBlockIndices[successorIndex];
            size_t stateIndex = (size_t)successorBlockIndex * 4u + activeLiveMask;
            if (successorBlockIndex < functionIr->basicBlockCount && !queuedStates[stateIndex]) {
                queuedStates[stateIndex] = ZR_TRUE;
                blockQueue[queueWrite] = successorBlockIndex;
                liveMaskQueue[queueWrite] = activeLiveMask;
                queueWrite++;
            }
        }
    }

    free(queuedStates);
    free(visitedStates);
    free(blockQueue);
    free(liveMaskQueue);
    return result;
}

TZrBool backend_aot_c_scalar_locals_slot_is_unread_after(const SZrAotExecIrFunction *functionIr,
                                                         TZrUInt32 slot,
                                                         TZrUInt32 execInstructionIndex) {
    const SZrFunction *function;
    TZrBool *queuedBlocks;
    TZrBool *visitedBlocks;
    TZrUInt32 *workQueue;
    TZrUInt32 queueRead;
    TZrUInt32 queueWrite;
    TZrUInt32 blockIndex;
    TZrUInt32 blockStart;
    TZrUInt32 blockEnd;
    TZrBool resetStillLive;
    TZrBool result;

    if (functionIr == ZR_NULL || functionIr->function == ZR_NULL) {
        return ZR_FALSE;
    }

    function = functionIr->function;
    if (function->exceptionHandlerCount > 0 ||
        backend_aot_c_scalar_locals_function_exports_slot(function, slot) ||
        function->instructionsList == ZR_NULL ||
        execInstructionIndex >= function->instructionsLength ||
        functionIr->basicBlocks == ZR_NULL ||
        functionIr->basicBlockCount == 0u ||
        !backend_aot_c_scalar_locals_find_exec_block_index_and_bounds(
                functionIr, execInstructionIndex, &blockIndex, &blockStart, &blockEnd) ||
        blockIndex >= functionIr->basicBlockCount ||
        blockEnd > function->instructionsLength) {
        return ZR_FALSE;
    }

    (void)blockStart;

    queuedBlocks = (TZrBool *)calloc((size_t)functionIr->basicBlockCount, sizeof(TZrBool));
    visitedBlocks = (TZrBool *)calloc((size_t)functionIr->basicBlockCount, sizeof(TZrBool));
    workQueue = (TZrUInt32 *)calloc((size_t)functionIr->basicBlockCount, sizeof(TZrUInt32));
    if (queuedBlocks == ZR_NULL || visitedBlocks == ZR_NULL || workQueue == ZR_NULL) {
        free(queuedBlocks);
        free(visitedBlocks);
        free(workQueue);
        return ZR_FALSE;
    }

    result = backend_aot_c_scalar_locals_reset_scan_dead_slot_block(functionIr,
                                                                   function,
                                                                   slot,
                                                                   execInstructionIndex + 1u,
                                                                   blockEnd,
                                                                   &resetStillLive);
    if (!result || !resetStillLive) {
        free(queuedBlocks);
        free(visitedBlocks);
        free(workQueue);
        return result;
    }

    queueRead = 0u;
    queueWrite = 0u;
    {
        const SZrAotExecIrBasicBlock *block = &functionIr->basicBlocks[blockIndex];
        TZrUInt32 successorIndex;
        for (successorIndex = 0u; successorIndex < block->successorCount; successorIndex++) {
            TZrUInt32 successorBlockIndex = block->successorBlockIndices[successorIndex];
            if (successorBlockIndex < functionIr->basicBlockCount && !queuedBlocks[successorBlockIndex]) {
                queuedBlocks[successorBlockIndex] = ZR_TRUE;
                workQueue[queueWrite++] = successorBlockIndex;
            }
        }
    }

    while (queueRead < queueWrite) {
        const SZrAotExecIrBasicBlock *block;
        TZrUInt32 successorIndex;
        TZrUInt32 activeBlockIndex = workQueue[queueRead++];

        if (activeBlockIndex >= functionIr->basicBlockCount || visitedBlocks[activeBlockIndex]) {
            continue;
        }

        visitedBlocks[activeBlockIndex] = ZR_TRUE;
        block = &functionIr->basicBlocks[activeBlockIndex];
        result = backend_aot_c_scalar_locals_reset_scan_dead_slot_block(
                functionIr,
                function,
                slot,
                block->firstExecInstructionIndex,
                block->firstExecInstructionIndex + block->instructionCount,
                &resetStillLive);
        if (!result) {
            break;
        }

        if (!resetStillLive) {
            continue;
        }

        for (successorIndex = 0u; successorIndex < block->successorCount; successorIndex++) {
            TZrUInt32 successorBlockIndex = block->successorBlockIndices[successorIndex];
            if (successorBlockIndex < functionIr->basicBlockCount && !queuedBlocks[successorBlockIndex]) {
                queuedBlocks[successorBlockIndex] = ZR_TRUE;
                workQueue[queueWrite++] = successorBlockIndex;
            }
        }
    }

    free(queuedBlocks);
    free(visitedBlocks);
    free(workQueue);
    return result;
}

TZrBool backend_aot_c_scalar_locals_reset_can_skip_value_slot(const SZrAotExecIrFunction *functionIr,
                                                              TZrUInt32 slot,
                                                              TZrUInt32 execInstructionIndex) {
    return (TZrBool)(backend_aot_c_scalar_locals_has_any_scalar_slot(functionIr, slot) &&
                     backend_aot_c_scalar_locals_slot_is_unread_after(functionIr, slot, execInstructionIndex));
}
