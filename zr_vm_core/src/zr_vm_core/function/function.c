//
// Created by HeJiahui on 2025/7/20.
//

#include "zr_vm_core/function.h"
#include <stdlib.h>
#include <string.h>
#include "zr_vm_core/function_identity.h"

#include "zr_vm_core/closure.h"
#include "zr_vm_core/execution.h"
#include "zr_vm_core/execution_budget.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/log.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/meta.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/ownership.h"
#include "zr_vm_core/profile.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/exception.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/type_layout.h"

#include "zr_vm_core/call_info.h"

#include "function/function_domain_internal.h"
#include "function/function_precall_internal.h"
#include "function/function_ir_owners_internal.h"
#include "function/function_return_internal.h"
#include "function/function_rest_parameters.h"
#include "gc/gc_internal.h"
#include "ownership/ownership_presence.h"
#include "gc/gc_temporary_roots.h"

/*
 * VM call setup/teardown stays on the main interpreter path. Keep the public
 * APIs intact while switching this file to raw stack access and no-profile
 * copy/reset helpers.
 */
static ZR_FORCE_INLINE void function_stack_copy_value_no_profile(struct SZrState *state,
                                                                 SZrTypeValueOnStack *destination,
                                                                 const SZrTypeValue *source) {
    SZrTypeValue *destinationValue = ZrCore_Stack_GetValueNoProfile(destination);

    ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, destinationValue);
    if (ZR_LIKELY(ZrCore_Value_TryCopyFastNoProfile(state, destinationValue, source))) {
        return;
    }

    ZrCore_Value_CopySlow(state, destinationValue, source);
}

static ZR_FORCE_INLINE void function_copy_value_slot_allowing_overlap_no_profile(struct SZrState *state,
                                                                                 SZrTypeValue *destination,
                                                                                 const SZrTypeValue *source) {
    SZrTypeValue snapshot;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(destination != ZR_NULL);
    ZR_ASSERT(source != ZR_NULL);

    if (destination == source) {
        return;
    }

    if (!ZrCore_Value_SlotsOverlapNoProfile(destination, source)) {
        ZrCore_Value_CopyNoProfile(state, destination, source);
        return;
    }

    snapshot = *source;
    ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, destination);
    *destination = snapshot;
}

static ZR_FORCE_INLINE void function_reset_value_slot_for_overwrite_no_profile(struct SZrState *state,
                                                                               SZrTypeValue *value) {
    ZR_ASSERT(value != ZR_NULL);

    ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, value);
    ZrCore_Value_ResetAsNullNoProfile(value);
}

static ZR_FORCE_INLINE void function_initialize_frame_value_slot_no_profile(SZrTypeValue *value) {
    ZR_ASSERT(value != ZR_NULL);

    ZrCore_Value_ResetAsNullNoProfile(value);
}

static ZR_FORCE_INLINE TZrUInt32 function_frame_layout_parameter_index_for_stack_slot(
        const SZrFunction *function,
        TZrUInt32 stackSlot) {
    TZrUInt32 parameterIndex = 0u;

    if (function == ZR_NULL || function->frameSlotLayouts == ZR_NULL) {
        return 0u;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];

        if (slotLayout->isParameter && slotLayout->stackSlot < stackSlot) {
            parameterIndex++;
        }
    }

    return parameterIndex;
}

#define ZrCore_Stack_GetValue ZrCore_Stack_GetValueNoProfile
#define ZrCore_Value_ResetAsNull ZrCore_Value_ResetAsNullNoProfile
#define ZrCore_Value_Copy ZrCore_Value_CopyNoProfile
#define ZrCore_Stack_CopyValue function_stack_copy_value_no_profile

static ZR_FORCE_INLINE TZrBool function_prepare_vm_callable_value(SZrState *state,
                                                                  TZrStackValuePointer stackPointer,
                                                                  SZrTypeValue **ioValue,
                                                                  SZrFunction **outFunction);

static ZR_FORCE_INLINE void function_write_vm_closure_value(SZrState *state,
                                                            SZrTypeValue *value,
                                                            SZrClosure *closure);

static ZR_FORCE_INLINE SZrRawObject *function_refresh_forwarded_raw_object(SZrRawObject *rawObject);

static ZR_FORCE_INLINE SZrFunction *function_refresh_forwarded_vm_function_value(SZrState *state,
                                                                                 SZrTypeValue *value);

static ZR_FORCE_INLINE SZrFunction *function_try_get_vm_closure_function(SZrState *state,
                                                                         const SZrTypeValue *value);

static ZR_FORCE_INLINE SZrFunction *function_try_prepare_cached_stateless_function_value(
        SZrState *state,
        SZrTypeValue *value);

static ZR_FORCE_INLINE SZrCallInfo *function_pre_call_known_or_generic(SZrState *state,
                                                                       TZrStackValuePointer stackPointer,
                                                                       const SZrTypeValue *knownCallable,
                                                                       TZrSize resultCount);

#define ZR_FUNCTION_NULL_STACK_SLOT                                                                                    \
    {                                                                                                                  \
        .value =                                                                                                       \
                {                                                                                                      \
                        .type = ZR_VALUE_TYPE_NULL,                                                                    \
                        .value.nativeObject.nativeUInt64 = 0,                                                          \
                        .isGarbageCollectable = ZR_FALSE,                                                              \
                        .isNative = ZR_TRUE,                                                                           \
                        .ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE,                                                 \
                        .ownershipControl = ZR_NULL,                                                                   \
                        .ownershipWeakRef = ZR_NULL,                                                                   \
                },                                                                                                     \
        .toBeClosedValueOffset = 0u,                                                                                   \
    }
#define ZR_FUNCTION_NULL_STACK_SLOTS_4                                                                                 \
    ZR_FUNCTION_NULL_STACK_SLOT, ZR_FUNCTION_NULL_STACK_SLOT, ZR_FUNCTION_NULL_STACK_SLOT, ZR_FUNCTION_NULL_STACK_SLOT
#define ZR_FUNCTION_NULL_STACK_SLOTS_16                                                                                \
    ZR_FUNCTION_NULL_STACK_SLOTS_4, ZR_FUNCTION_NULL_STACK_SLOTS_4, ZR_FUNCTION_NULL_STACK_SLOTS_4,                    \
            ZR_FUNCTION_NULL_STACK_SLOTS_4

/* Frames are cleared on every call, so whole runs of slots are copied from here. */
static const SZrTypeValueOnStack CZrFunctionNullStackSlots[] = {
        ZR_FUNCTION_NULL_STACK_SLOTS_16,
        ZR_FUNCTION_NULL_STACK_SLOTS_16,
        ZR_FUNCTION_NULL_STACK_SLOTS_16,
        ZR_FUNCTION_NULL_STACK_SLOTS_16,
};

#define ZR_FUNCTION_NULL_STACK_SLOT_COUNT (sizeof(CZrFunctionNullStackSlots) / sizeof(CZrFunctionNullStackSlots[0]))

static ZR_FORCE_INLINE SZrCallInfo *function_pre_call_vm(struct SZrState *state,
                                                         TZrStackValuePointer stackPointer,
                                                         TZrSize resultCount,
                                                         TZrStackValuePointer returnDestination,
                                                         SZrFunction *function);

static ZR_FORCE_INLINE SZrCallInfo *function_pre_call_resolved_vm(struct SZrState *state,
                                                                  TZrStackValuePointer stackPointer,
                                                                  SZrFunction *function,
                                                                  TZrSize argumentsCount,
                                                                  TZrSize resultCount,
                                                                  TZrStackValuePointer returnDestination);

static ZR_FORCE_INLINE SZrCallInfo *function_pre_call_resolved_vm_internal(struct SZrState *state,
                                                                           TZrStackValuePointer stackPointer,
                                                                           SZrFunction *function,
                                                                           TZrSize argumentsCount,
                                                                           TZrSize resultCount,
                                                                           TZrStackValuePointer returnDestination,
                                                                           TZrBool stackTopPrepared,
                                                                           TZrStackValuePointer argumentSourceFrameBase,
                                                                           TZrUInt32 argumentSourceStartSlot,
                                                                           TZrBool hasArgumentSourceFrame,
                                                                           TZrStackValuePointer receiverSourceFrameBase,
                                                                           TZrUInt32 receiverSourceSlot,
                                                                           TZrBool hasReceiverSourceFrame);

static ZR_FORCE_INLINE TZrBool function_native_frame_has_pending_close_work(
        const SZrState *state,
        const SZrCallInfo *callInfo);

static ZR_FORCE_INLINE void function_post_call_single_result_no_debug_fast(
        SZrState *state,
        SZrCallInfo *callInfo,
        TZrSize resultCount);

static ZR_FORCE_INLINE void function_init_stack_local_native_call_info(
        SZrState *state,
        SZrCallInfo *callInfo,
        SZrCallInfo *previous,
        TZrStackValuePointer basePointer,
        TZrStackValuePointer topPointer);

static ZR_FORCE_INLINE void function_restore_stack_local_call_info_next_link(
        SZrCallInfo *callInfo);

static ZR_FORCE_INLINE TZrMemoryOffset function_save_stack_pointer_offset_fast(
        const SZrState *state,
        TZrStackValuePointer stackPointer) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    return (TZrMemoryOffset)((TZrBytePtr)stackPointer - (TZrBytePtr)state->stackBase.valuePointer);
}

static ZR_FORCE_INLINE TZrStackValuePointer function_restore_stack_pointer_offset_fast(
        SZrState *state,
        TZrMemoryOffset offset) {
    ZR_ASSERT(state != ZR_NULL);
    return ZR_CAST_STACK_VALUE((TZrBytePtr)state->stackBase.valuePointer + offset);
}

TZrStackValuePointer ZrCore_Function_CheckStack(struct SZrState *state, TZrSize size, TZrStackValuePointer stackPointer) {
    // Check capacity relative to the actual scratch base, not only the current
    // stackTop. Some meta/native paths allocate above stackTop at functionTop.
    if (ZR_UNLIKELY(state->stackTail.valuePointer - stackPointer < (TZrMemoryOffset) size)) {
        TZrMemoryOffset relative = ZrCore_Stack_SavePointerAsOffset(state, stackPointer);
        TZrSize requiredSize = (TZrSize) (stackPointer - state->stackBase.valuePointer) + size;
        ZrCore_Stack_GrowTo(state, requiredSize, ZR_TRUE);
        TZrStackValuePointer restoredStackPointer = ZrCore_Stack_LoadOffsetToPointer(state, relative);
        return restoredStackPointer;
    }
    return stackPointer;
}

SZrFunction *ZrCore_Function_New(struct SZrState *state) {
    SZrRawObject *newObject = ZrCore_RawObject_New(state, ZR_VALUE_TYPE_FUNCTION, sizeof(SZrFunction), ZR_FALSE);
    if (newObject == ZR_NULL) {
        return ZR_NULL;
    }
    SZrFunction *function = ZR_CAST_FUNCTION(state, newObject);
    function->ownedAotIr = ZR_NULL;
    function->ownedExecIr = ZR_NULL;
    function->hostRootOwner = ZR_NULL;
    function->constantValueList = ZR_NULL;
    function->constantValueLength = 0;
    function->childFunctionList = ZR_NULL;
    function->childFunctionLength = 0;
    function->childFunctionGraphIsBorrowed = ZR_FALSE;
    function->ownerFunction = ZR_NULL;
    function->instructionsList = ZR_NULL;
    function->instructionsLength = 0;
    function->instructionsVerified = ZR_FALSE;
    function->executionLocationInfoList = ZR_NULL;
    function->executionLocationInfoLength = 0;
    function->catchClauseList = ZR_NULL;
    function->catchClauseCount = 0;
    function->exceptionHandlerList = ZR_NULL;
    function->exceptionHandlerCount = 0;
    function->lineInSourceList = ZR_NULL;
    function->closureValueList = ZR_NULL;
    function->closureValueLength = 0;
    function->parameterCount = 0;
    function->hasVariableArguments = ZR_FALSE;
    function->stackSize = 0;
    function->vmEntryClearStackSizePlusOne = 0;
    function->frameByteSize = 0;
    function->frameByteAlign = 0;
    function->frameSlotLayoutLength = 0;
    function->frameSlotLayouts = ZR_NULL;
    function->frameGcSummaryLayouts = ZR_NULL;
    function->frameGcSlotBitmap = ZR_NULL;
    function->frameGcSummaryLength = 0u;
    function->frameGcSummaryByteSize = 0u;
    function->frameGcFirstSlot = 0u;
    function->frameGcEndSlot = 0u;
    function->frameGcSummaryValid = ZR_FALSE;
    function->frameGcLayoutsPresent = ZR_FALSE;
    function->frameGcInlineLayoutsPresent = ZR_FALSE;
    function->prototypeFrameTypeLayouts = ZR_NULL;
    function->prototypeFrameTypeLayoutFields = ZR_NULL;
    function->prototypeFrameTypeLayoutStates = ZR_NULL;
    function->prototypeFrameTypeLayoutRegistry = ZR_NULL;
    function->nativeFunctionIndex = 0u;
    function->prototypeFrameFieldCaches = ZR_NULL;
    function->prototypeFrameTypeLayoutLength = 0;
    function->prototypeFrameTypeLayoutFieldCount = 0;
    function->prototypeFrameTypeLayoutFieldCapacity = 0;
    function->prototypeContextFunction = ZR_NULL;
    function->metadataCodeRegistration = ZR_NULL;
    function->metadataTypeLayoutCount = 0;
    function->metadataGcDescriptorCount = 0;
    function->moduleMetadataBindings = ZR_NULL;
    function->moduleMetadataBindingLength = 0;
    function->moduleMetadataBindingCapacity = 0;
    function->nativeImportContracts = ZR_NULL;
    function->nativeImportContractLength = 0;
    function->directValueParameterCountPlusOne = 0;
    function->directValueParameterScanLength = 0;
    function->directValueFrameSlotCountPlusOne = 0;
    function->generatedFrameSlotCountPlusOne = 0;
    function->testManifestData = ZR_NULL;
    function->testManifestDataLength = 0;
    function->localVariableList = ZR_NULL;
    function->localVariableLength = 0;
    function->lineInSourceStart = 0;
    function->lineInSourceEnd = 0;
    function->importScope.resolve = ZR_NULL;
    function->importScope.token = 0;
    function->sourceCodeList = ZR_NULL;
    function->sourceHash = ZR_NULL;
    function->exportedVariables = ZR_NULL;
    function->exportedVariableLength = 0;
    function->typedLocalBindings = ZR_NULL;
    function->typedLocalBindingLength = 0;
    function->typedClosureBindings = ZR_NULL;
    function->typedClosureBindingLength = 0;
    function->typedExportedSymbols = ZR_NULL;
    function->typedExportedSymbolLength = 0;
    function->schedulerSourceFacts = ZR_NULL;
    function->schedulerSourceFactLength = 0;
    function->metadataTokenRecords = ZR_NULL;
    function->metadataTokenRecordLength = 0;
    function->moduleMetadataTokenRecords = ZR_NULL;
    function->moduleMetadataTokenRecordLength = 0;
    function->signatureBlobHeap = ZR_NULL;
    function->signatureBlobHeapLength = 0;
    function->metadataStringHeap = ZR_NULL;
    function->metadataStringHeapLength = 0;
    function->moduleSignatureHash = 0;
    function->moduleVersion = ZR_NULL;
    function->staticImports = ZR_NULL;
    function->staticImportLength = 0;
    function->moduleEntryEffects = ZR_NULL;
    function->moduleEntryEffectLength = 0;
    function->exportedCallableSummaries = ZR_NULL;
    function->exportedCallableSummaryLength = 0;
    function->topLevelCallableBindings = ZR_NULL;
    function->topLevelCallableBindingLength = 0;
    function->parameterMetadata = ZR_NULL;
    function->parameterMetadataCount = 0;
    function->hasCallableReturnType = ZR_FALSE;
    ZrCore_Memory_RawSet(&function->callableReturnType, 0, sizeof(function->callableReturnType));
    function->callableReturnType.baseType = ZR_VALUE_TYPE_OBJECT;
    function->callableReturnType.elementBaseType = ZR_VALUE_TYPE_OBJECT;
    function->compileTimeVariableInfos = ZR_NULL;
    function->compileTimeVariableInfoLength = 0;
    function->compileTimeFunctionInfos = ZR_NULL;
    function->compileTimeFunctionInfoLength = 0;
    function->escapeBindings = ZR_NULL;
    function->escapeBindingLength = 0;
    function->returnEscapeSlots = ZR_NULL;
    function->returnEscapeSlotCount = 0;
    function->hasDecoratorMetadata = ZR_FALSE;
    ZrCore_Value_ResetAsNull(&function->decoratorMetadataValue);
    function->decoratorNames = ZR_NULL;
    function->decoratorCount = 0;
    function->memberEntries = ZR_NULL;
    function->memberEntryLength = 0;
    function->functionName = ZR_NULL;  // 函数名，匿名函数为 ZR_NULL
    function->prototypeData = ZR_NULL;
    function->prototypeDataLength = 0;
    function->prototypeCount = 0;
    function->prototypeInstances = ZR_NULL;
    function->prototypeInstancesLength = 0;
    function->semIrTypeTable = ZR_NULL;
    function->semIrTypeTableLength = 0;
    function->semIrOwnershipTable = ZR_NULL;
    function->semIrOwnershipTableLength = 0;
    function->semIrEffectTable = ZR_NULL;
    function->semIrEffectTableLength = 0;
    function->semIrBlockTable = ZR_NULL;
    function->semIrBlockTableLength = 0;
    function->semIrInstructions = ZR_NULL;
    function->semIrInstructionLength = 0;
    function->semIrDeoptTable = ZR_NULL;
    function->semIrDeoptTableLength = 0;
    function->callSiteCaches = ZR_NULL;
    function->callSiteCacheLength = 0;
    function->callBindingGeneration = 1u;
    function->callBindingInstructionMap = ZR_NULL;
    function->callBindingInstructionMapLength = 0u;
    ZrCore_Memory_RawSet(&function->sourceCallableIdentity, 0, sizeof(function->sourceCallableIdentity));
    function->hasSourceCallableIdentity = ZR_FALSE;
    function->cachedStatelessClosure = ZR_NULL;
    function->cachedNativeClosure = ZR_NULL;
    function->hasOpenCallableSignature = ZR_FALSE;
    return function;
}

static TZrBool function_matches_inline_child(const SZrFunction *left, const SZrFunction *right) {
    return ZrCore_Function_HasSameDefinition(left, right);
}

static const SZrFunction *function_resolve_closure_target_from_constant(const SZrTypeValue *constant) {
    SZrRawObject *rawObject;

    if (constant == ZR_NULL || constant->value.object == ZR_NULL ||
        (constant->type != ZR_VALUE_TYPE_FUNCTION && constant->type != ZR_VALUE_TYPE_CLOSURE)) {
        return ZR_NULL;
    }

    rawObject = constant->value.object;
    if (rawObject->type == ZR_RAW_OBJECT_TYPE_FUNCTION) {
        return ZR_CAST(const SZrFunction *, rawObject);
    }

    if (rawObject->type == ZR_RAW_OBJECT_TYPE_CLOSURE && !constant->isNative) {
        const SZrClosure *closure = ZR_CAST(const SZrClosure *, rawObject);
        return closure != ZR_NULL ? closure->function : ZR_NULL;
    }

    return ZR_NULL;
}

static TZrBool function_child_graph_contains_target(const SZrFunction *function, const SZrFunction *target) {
    if (function == ZR_NULL || target == ZR_NULL || function->childFunctionList == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 childIndex = 0; childIndex < function->childFunctionLength; childIndex++) {
        const SZrFunction *childFunction = &function->childFunctionList[childIndex];
        if (childFunction == target || function_child_graph_contains_target(childFunction, target)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static TZrBool function_validate_create_closure_targets_in_child_graph_recursive(const SZrFunction *function) {
    if (function == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 instructionIndex = 0; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode) instruction->instruction.operationCode;

        if (opcode == ZR_INSTRUCTION_ENUM(CREATE_CLOSURE)) {
            TZrUInt32 constantIndex = instruction->instruction.operand.operand1[0];
            const SZrFunction *targetFunction;

            if (function->constantValueList == ZR_NULL || constantIndex >= function->constantValueLength) {
                return ZR_FALSE;
            }

            targetFunction = function_resolve_closure_target_from_constant(&function->constantValueList[constantIndex]);
            if (targetFunction == ZR_NULL || !function_child_graph_contains_target(function, targetFunction)) {
                for (TZrUInt32 childIndex = 0; childIndex < function->childFunctionLength; childIndex++) {
                    const SZrFunction *childFunction = &function->childFunctionList[childIndex];
                    ZrCore_Log_Diagnosticf(ZR_NULL,
                                           ZR_LOG_LEVEL_ERROR,
                                           ZR_OUTPUT_CHANNEL_STDERR,
                                           "[closure-graph]   child[%u]=%p name=%s params=%u instr=%u lines=%u-%u\n",
                                           (unsigned)childIndex,
                                           (const void *)childFunction,
                                           childFunction->functionName != ZR_NULL
                                                   ? ZrCore_String_GetNativeString(childFunction->functionName)
                                                   : "<anonymous>",
                                           (unsigned)childFunction->parameterCount,
                                           (unsigned)childFunction->instructionsLength,
                                           (unsigned)childFunction->lineInSourceStart,
                                           (unsigned)childFunction->lineInSourceEnd);
                }
                ZrCore_Log_Diagnosticf(ZR_NULL,
                                       ZR_LOG_LEVEL_ERROR,
                                       ZR_OUTPUT_CHANNEL_STDERR,
                                       "[closure-graph] function=%s ptr=%p instr=%u const=%u target=%p targetName=%s params=%u instrs=%u lines=%u-%u childCount=%u\n",
                                       function->functionName != ZR_NULL
                                               ? ZrCore_String_GetNativeString(function->functionName)
                                               : "<anonymous>",
                                       (const void *)function,
                                       (unsigned)instructionIndex,
                                       (unsigned)constantIndex,
                                       (const void *)targetFunction,
                                       (targetFunction != ZR_NULL && targetFunction->functionName != ZR_NULL)
                                               ? ZrCore_String_GetNativeString(targetFunction->functionName)
                                               : "<anonymous>",
                                       targetFunction != ZR_NULL ? (unsigned)targetFunction->parameterCount : 0u,
                                       targetFunction != ZR_NULL ? (unsigned)targetFunction->instructionsLength : 0u,
                                       targetFunction != ZR_NULL ? (unsigned)targetFunction->lineInSourceStart : 0u,
                                       targetFunction != ZR_NULL ? (unsigned)targetFunction->lineInSourceEnd : 0u,
                                       (unsigned)function->childFunctionLength);
                return ZR_FALSE;
            }
        }
    }

    for (TZrUInt32 childIndex = 0; childIndex < function->childFunctionLength; childIndex++) {
        if (!function_validate_create_closure_targets_in_child_graph_recursive(&function->childFunctionList[childIndex])) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

static void function_note_generated_frame_slot(TZrUInt32 slotIndex, TZrUInt32 *ioSlotCount) {
    TZrUInt32 requiredSlotCount;

    if (ioSlotCount == ZR_NULL) {
        return;
    }

    requiredSlotCount = slotIndex + 1u;
    if (requiredSlotCount > *ioSlotCount) {
        *ioSlotCount = requiredSlotCount;
    }
}

static void function_note_generated_call_span(TZrUInt32 callBaseSlot, TZrUInt32 argumentCount, TZrUInt32 *ioSlotCount) {
    function_note_generated_frame_slot(callBaseSlot, ioSlotCount);
    if (argumentCount > 0u && callBaseSlot <= UINT32_MAX - argumentCount) {
        function_note_generated_frame_slot(callBaseSlot + argumentCount, ioSlotCount);
    }
}

static TZrUInt32 function_scan_generated_frame_slot_count(
        const SZrFunction *function) {
    TZrUInt32 slotCount;

    if (function == ZR_NULL) {
        return 0u;
    }

    slotCount = function->stackSize;
    for (TZrUInt32 instructionIndex = 0; instructionIndex < function->instructionsLength; instructionIndex++) {
        const TZrInstruction *instruction = &function->instructionsList[instructionIndex];
        EZrInstructionCode opcode = (EZrInstructionCode)instruction->instruction.operationCode;
        TZrUInt32 destinationSlot = instruction->instruction.operandExtra;
        TZrUInt32 operandA1 = instruction->instruction.operand.operand1[0];
        TZrUInt32 operandB1 = instruction->instruction.operand.operand1[1];

        switch (opcode) {
            case ZR_INSTRUCTION_ENUM(GET_CONSTANT):
            case ZR_INSTRUCTION_ENUM(CREATE_CLOSURE):
            case ZR_INSTRUCTION_ENUM(GET_GLOBAL):
            case ZR_INSTRUCTION_ENUM(GET_SUB_FUNCTION):
            case ZR_INSTRUCTION_ENUM(CREATE_OBJECT):
            case ZR_INSTRUCTION_ENUM(CREATE_ARRAY):
            case ZR_INSTRUCTION_ENUM(CREATE_INLINE_ARRAY):
            case ZR_INSTRUCTION_ENUM(CATCH):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(BIND_INLINE_ARRAY_ELEMENT_PLACE):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(operandA1, &slotCount);
                function_note_generated_frame_slot(operandB1, &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(GET_STACK):
            case ZR_INSTRUCTION_ENUM(SET_STACK):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot((TZrUInt32)instruction->instruction.operand.operand2[0], &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(GET_CLOSURE):
            case ZR_INSTRUCTION_ENUM(SET_CLOSURE):
            case ZR_INSTRUCTION_ENUM(GETUPVAL):
            case ZR_INSTRUCTION_ENUM(SETUPVAL):
            case ZR_INSTRUCTION_ENUM(TO_BOOL):
            case ZR_INSTRUCTION_ENUM(TO_INT):
            case ZR_INSTRUCTION_ENUM(TO_UINT):
            case ZR_INSTRUCTION_ENUM(TO_FLOAT):
            case ZR_INSTRUCTION_ENUM(TO_FLOAT_SIGNED):
            case ZR_INSTRUCTION_ENUM(TO_FLOAT_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(TO_INT_FLOAT):
            case ZR_INSTRUCTION_ENUM(TO_INT_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(TO_UINT_FLOAT):
            case ZR_INSTRUCTION_ENUM(TO_UINT_SIGNED):
            case ZR_INSTRUCTION_ENUM(TO_STRING):
            case ZR_INSTRUCTION_ENUM(TO_STRUCT):
            case ZR_INSTRUCTION_ENUM(TO_OBJECT):
            case ZR_INSTRUCTION_ENUM(NEG):
            case ZR_INSTRUCTION_ENUM(NEG_SIGNED):
            case ZR_INSTRUCTION_ENUM(NEG_FLOAT):
            case ZR_INSTRUCTION_ENUM(ITER_INIT):
            case ZR_INSTRUCTION_ENUM(ITER_MOVE_NEXT):
            case ZR_INSTRUCTION_ENUM(ITER_CURRENT):
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT):
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):
            case ZR_INSTRUCTION_ENUM(BITWISE_NOT):
            case ZR_INSTRUCTION_ENUM(OWN_UNIQUE):
            case ZR_INSTRUCTION_ENUM(OWN_BORROW):
            case ZR_INSTRUCTION_ENUM(OWN_LOAN):
            case ZR_INSTRUCTION_ENUM(OWN_SHARE):
            case ZR_INSTRUCTION_ENUM(OWN_DEGRADE):
            case ZR_INSTRUCTION_ENUM(OWN_DETACH):
            case ZR_INSTRUCTION_ENUM(OWN_WAKE):
            case ZR_INSTRUCTION_ENUM(OWN_DROP):
            case ZR_INSTRUCTION_ENUM(OWN_RETURN_LOAN):
            case ZR_INSTRUCTION_ENUM(OWN_VIEW_SHARED):
            case ZR_INSTRUCTION_ENUM(OWN_VIEW_MUT):
            case ZR_INSTRUCTION_ENUM(OWN_INTO_GC_BOX):
            case ZR_INSTRUCTION_ENUM(OWN_RETURN_TO_GC):
            case ZR_INSTRUCTION_ENUM(TYPEOF):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(operandA1, &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(GET_MEMBER):
            case ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT):
            case ZR_INSTRUCTION_ENUM(META_GET):
            case ZR_INSTRUCTION_ENUM(SUPER_META_GET_CACHED):
            case ZR_INSTRUCTION_ENUM(SUPER_META_GET_STATIC_CACHED):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(operandA1, &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(SET_MEMBER):
            case ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT):
            case ZR_INSTRUCTION_ENUM(META_SET):
            case ZR_INSTRUCTION_ENUM(SUPER_META_SET_CACHED):
            case ZR_INSTRUCTION_ENUM(SUPER_META_SET_STATIC_CACHED):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(operandA1, &slotCount);
                break;
            case ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT_NULL):
                function_note_generated_frame_slot(operandA1, &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(GET_BY_INDEX):
            case ZR_INSTRUCTION_ENUM(SET_BY_INDEX):
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT):
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_ITEMS):
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_PLAIN_DEST):
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST):
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT):
            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT_ITEMS):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(operandA1, &slotCount);
                function_note_generated_frame_slot(operandB1, &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_BIND_ITEMS):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot((TZrUInt32)instruction->instruction.operand.operand2[0], &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(ADD):
            case ZR_INSTRUCTION_ENUM(ADD_INT):
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED):
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_PLAIN_DEST):
            case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_PLAIN_DEST):
            case ZR_INSTRUCTION_ENUM(ADD_FLOAT):
            case ZR_INSTRUCTION_ENUM(ADD_STRING):
            case ZR_INSTRUCTION_ENUM(SUB):
            case ZR_INSTRUCTION_ENUM(SUB_INT):
            case ZR_INSTRUCTION_ENUM(SUB_SIGNED):
            case ZR_INSTRUCTION_ENUM(SUB_SIGNED_PLAIN_DEST):
            case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_PLAIN_DEST):
            case ZR_INSTRUCTION_ENUM(SUB_FLOAT):
            case ZR_INSTRUCTION_ENUM(MUL):
            case ZR_INSTRUCTION_ENUM(MUL_SIGNED):
            case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_PLAIN_DEST):
            case ZR_INSTRUCTION_ENUM(MUL_FLOAT):
            case ZR_INSTRUCTION_ENUM(DIV):
            case ZR_INSTRUCTION_ENUM(DIV_SIGNED):
            case ZR_INSTRUCTION_ENUM(DIV_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(DIV_FLOAT):
            case ZR_INSTRUCTION_ENUM(DIV_UNSIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(MOD):
            case ZR_INSTRUCTION_ENUM(MOD_SIGNED):
            case ZR_INSTRUCTION_ENUM(MOD_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(MOD_FLOAT):
            case ZR_INSTRUCTION_ENUM(MOD_UNSIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(POW):
            case ZR_INSTRUCTION_ENUM(POW_SIGNED):
            case ZR_INSTRUCTION_ENUM(POW_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(POW_FLOAT):
            case ZR_INSTRUCTION_ENUM(SHIFT_LEFT):
            case ZR_INSTRUCTION_ENUM(SHIFT_LEFT_INT):
            case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT):
            case ZR_INSTRUCTION_ENUM(SHIFT_RIGHT_INT):
            case ZR_INSTRUCTION_ENUM(LOGICAL_AND):
            case ZR_INSTRUCTION_ENUM(LOGICAL_OR):
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_SIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_FLOAT):
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_SIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_FLOAT):
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL):
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL):
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL):
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL):
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_SIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_SIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_FLOAT):
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_FLOAT):
            case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_STRING):
            case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_STRING):
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_SIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_FLOAT):
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_SIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_UNSIGNED):
            case ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_FLOAT):
            case ZR_INSTRUCTION_ENUM(BITWISE_AND):
            case ZR_INSTRUCTION_ENUM(BITWISE_OR):
            case ZR_INSTRUCTION_ENUM(BITWISE_XOR):
            case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_LEFT):
            case ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_RIGHT):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(operandA1, &slotCount);
                function_note_generated_frame_slot(operandB1, &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(FUNCTION_CALL):
            case ZR_INSTRUCTION_ENUM(FUNCTION_TAIL_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_TAIL_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_TAIL_CALL):
            case ZR_INSTRUCTION_ENUM(DYN_CALL):
            case ZR_INSTRUCTION_ENUM(DYN_TAIL_CALL):
            case ZR_INSTRUCTION_ENUM(META_CALL):
            case ZR_INSTRUCTION_ENUM(META_TAIL_CALL):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_call_span(operandA1, operandB1, &slotCount);
                break;
            case ZR_INSTRUCTION_ENUM(FUNCTION_CALL_SPREAD):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                if (operandB1 < UINT32_MAX) {
                    function_note_generated_call_span(
                            operandA1, operandB1 + 1u, &slotCount);
                }
                break;
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                if (function->callSiteCaches != ZR_NULL && operandA1 < function->callSiteCacheLength) {
                    function_note_generated_call_span(destinationSlot,
                                                     function->callSiteCaches[operandA1].argumentCount,
                                                     &slotCount);
                }
                break;
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(instruction->instruction.operand.operand0[1], &slotCount);
                function_note_generated_frame_slot(instruction->instruction.operand.operand0[2], &slotCount);
                if (function->callSiteCaches != ZR_NULL &&
                    instruction->instruction.operand.operand0[0] < function->callSiteCacheLength) {
                    function_note_generated_call_span(
                            destinationSlot,
                            function->callSiteCaches[instruction->instruction.operand.operand0[0]].argumentCount,
                            &slotCount);
                }
                break;
            case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_call_span(destinationSlot, operandB1, &slotCount);
                break;
            case ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL_RECV_U8):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(instruction->instruction.operand.operand0[1], &slotCount);
                function_note_generated_call_span(destinationSlot,
                                                  instruction->instruction.operand.operand0[2],
                                                  &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_TAIL_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_META_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_CACHED):
            case ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_CACHED):
            case ZR_INSTRUCTION_ENUM(SUPER_META_CALL_CACHED):
            case ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_CACHED):
            case ZR_INSTRUCTION_ENUM(SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE):
            case ZR_INSTRUCTION_ENUM(SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(operandA1, &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(JUMP_IF):
            case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):
            case ZR_INSTRUCTION_ENUM(JUMP_IF_NULL):
            case ZR_INSTRUCTION_ENUM(REQUIRE_NON_NULL):
            case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                break;
            case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(operandA1, &slotCount);
                break;
            case ZR_INSTRUCTION_ENUM(MARK_CLOSE_PROXY):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(operandA1, &slotCount);
                break;
            case ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(instruction->instruction.operand.operand0[0], &slotCount);
                function_note_generated_frame_slot(instruction->instruction.operand.operand0[1], &slotCount);
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
            case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
            case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                function_note_generated_frame_slot(operandA1, &slotCount);
                break;
            case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
            case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
                function_note_generated_frame_slot(destinationSlot, &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(THROW):
            case ZR_INSTRUCTION_ENUM(SET_PENDING_RETURN):
            case ZR_INSTRUCTION_ENUM(FUNCTION_RETURN):
                function_note_generated_frame_slot(operandA1, &slotCount);
                break;

            case ZR_INSTRUCTION_ENUM(JUMP):
            case ZR_INSTRUCTION_ENUM(TRY):
            case ZR_INSTRUCTION_ENUM(END_TRY):
            case ZR_INSTRUCTION_ENUM(END_FINALLY):
            case ZR_INSTRUCTION_ENUM(SET_PENDING_BREAK):
            case ZR_INSTRUCTION_ENUM(SET_PENDING_CONTINUE):
            case ZR_INSTRUCTION_ENUM(MARK_TO_BE_CLOSED):
            case ZR_INSTRUCTION_ENUM(CLOSE_SCOPE):
            case ZR_INSTRUCTION_ENUM(SET_CONSTANT):
            default:
                break;
        }
    }

    return slotCount;
}

TZrUInt32 ZrCore_Function_GetGeneratedFrameSlotCount(
        const SZrFunction *function) {
    if (function == ZR_NULL) {
        return 0u;
    }
    if (function->generatedFrameSlotCountPlusOne != 0u) {
        return function->generatedFrameSlotCountPlusOne - 1u;
    }
    return function_scan_generated_frame_slot_count(function);
}

const SZrFunctionFrameSlotLayout *ZrCore_Function_FindFrameSlotLayout(const SZrFunction *function,
                                                                      TZrUInt32 stackSlot) {
    if (function == ZR_NULL || function->frameSlotLayouts == ZR_NULL) {
        return ZR_NULL;
    }

    if (stackSlot < function->frameSlotLayoutLength &&
        function->frameSlotLayouts[stackSlot].stackSlot == stackSlot) {
        return &function->frameSlotLayouts[stackSlot];
    }

    for (TZrUInt32 index = 0; index < function->frameSlotLayoutLength; index++) {
        if (function->frameSlotLayouts[index].stackSlot == stackSlot) {
            return &function->frameSlotLayouts[index];
        }
    }

    return ZR_NULL;
}

void ZrCore_Function_FinalizeDirectFrameValueSlots(SZrFunction *function) {
    TZrUInt32 minimumByteOffset;
    TZrUInt32 generatedFrameSlotCount;
    TZrUInt32 directParameterCount = 0u;
    TZrUInt32 directParameterScanLength = 0u;
    TZrBool allDirectValueSlots = ZR_TRUE;
    TZrBool allPackedDirectValueSlots = ZR_TRUE;

    if (function == ZR_NULL) {
        return;
    }
    ZrCore_Function_FinalizeFrameGcCoverage(function);
    function->directValueParameterCountPlusOne = 0u;
    function->directValueParameterScanLength = 0u;
    function->directValueFrameSlotCountPlusOne = 0u;
    function->generatedFrameSlotCountPlusOne = 0u;
    generatedFrameSlotCount = function_scan_generated_frame_slot_count(function);
    if (generatedFrameSlotCount < UINT32_MAX) {
        function->generatedFrameSlotCountPlusOne = generatedFrameSlotCount + 1u;
    }
    if (function->frameSlotLayouts == ZR_NULL) {
        return;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        function->frameSlotLayouts[index].reserved0 &=
                (TZrUInt16)~ZR_FUNCTION_FRAME_SLOT_FLAG_DIRECT_VALUE;
    }

    if (function->frameSlotLayoutLength == 0u ||
        function->frameSlotLayoutLength != function->stackSize ||
        function->stackSize > UINT32_MAX / (TZrUInt32)sizeof(SZrTypeValueOnStack)) {
        return;
    }

    minimumByteOffset = function->stackSize * (TZrUInt32)sizeof(SZrTypeValueOnStack);
    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        TZrUInt64 expectedByteOffset =
                (TZrUInt64)minimumByteOffset +
                (TZrUInt64)index * (TZrUInt64)sizeof(SZrTypeValueOnStack);

        if (expectedByteOffset > UINT32_MAX ||
            slotLayout->byteOffset != (TZrUInt32)expectedByteOffset ||
            slotLayout->byteSize != (TZrUInt32)sizeof(SZrTypeValue) ||
            (TZrBool)slotLayout->isParameter !=
                    (TZrBool)(index < function->parameterCount)) {
            allPackedDirectValueSlots = ZR_FALSE;
        }

        if (slotLayout->stackSlot != index ||
            (slotLayout->reserved0 &
             (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
              ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS |
              ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS)) != 0u ||
            slotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            slotLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue) ||
            slotLayout->byteAlign == 0u ||
            (slotLayout->byteAlign & (slotLayout->byteAlign - 1u)) != 0u ||
            slotLayout->byteOffset < minimumByteOffset ||
            slotLayout->byteOffset > function->frameByteSize ||
            slotLayout->byteSize > function->frameByteSize - slotLayout->byteOffset ||
            slotLayout->byteOffset % slotLayout->byteAlign != 0u) {
            continue;
        }

        slotLayout->reserved0 |= ZR_FUNCTION_FRAME_SLOT_FLAG_DIRECT_VALUE;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout =
                &function->frameSlotLayouts[index];

        if (!ZrCore_Function_IsDirectFrameValueSlotLayout(function, slotLayout) ||
            slotLayout->reserved0 != ZR_FUNCTION_FRAME_SLOT_FLAG_DIRECT_VALUE) {
            allDirectValueSlots = ZR_FALSE;
            break;
        }
    }
    if (allDirectValueSlots && allPackedDirectValueSlots &&
        function->frameSlotLayoutLength < UINT32_MAX) {
        function->directValueFrameSlotCountPlusOne =
                function->frameSlotLayoutLength + 1u;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout =
                &function->frameSlotLayouts[index];

        if (slotLayout->stackSlot != index) {
            return;
        }
        if (!slotLayout->isParameter) {
            continue;
        }
        if ((slotLayout->reserved0 &
             ZR_FUNCTION_FRAME_SLOT_FLAG_DIRECT_VALUE) == 0u ||
            directParameterCount == UINT32_MAX - 1u) {
            return;
        }
        directParameterCount++;
        directParameterScanLength = index + 1u;
    }

    function->directValueParameterCountPlusOne = directParameterCount + 1u;
    function->directValueParameterScanLength = directParameterScanLength;
}

SZrTypeValue *ZrCore_Function_TryGetDirectFrameValueSlot(
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 stackSlot) {
    SZrTypeValue *directValue = ZR_NULL;

    if (function != ZR_NULL && function->frameSlotLayouts != ZR_NULL &&
        stackSlot < function->frameSlotLayoutLength) {
        directValue = ZrCore_Function_TryGetDirectFrameValueSlotLayout(
                function,
                &function->frameSlotLayouts[stackSlot],
                frameBase);
    }

    ZrCore_Profile_RecordHelperCurrent(
            directValue != ZR_NULL
                    ? ZR_PROFILE_HELPER_FRAME_VALUE_SLOT_DIRECT
                    : ZR_PROFILE_HELPER_FRAME_VALUE_SLOT_CHECKED);
    return directValue;
}

static TZrBool function_has_return_escape_slot(const SZrFunction *function, TZrUInt32 stackSlot) {
    if (function == ZR_NULL || function->returnEscapeSlots == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0; index < function->returnEscapeSlotCount; index++) {
        if (function->returnEscapeSlots[index] == stackSlot) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static const SZrFunctionLocalVariable *function_find_local_escape_variable(const SZrFunction *function,
                                                                           TZrUInt32 stackSlot) {
    if (function == ZR_NULL || function->localVariableList == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrUInt32 index = 0; index < function->localVariableLength; index++) {
        const SZrFunctionLocalVariable *local = &function->localVariableList[index];
        if (local->stackSlot == stackSlot &&
            (local->escapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN) != 0u) {
            return local;
        }
    }

    return ZR_NULL;
}

static const SZrFunctionEscapeBinding *function_find_return_escape_binding(const SZrFunction *function,
                                                                           TZrUInt32 stackSlot) {
    if (function == ZR_NULL || function->escapeBindings == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrUInt32 index = 0; index < function->escapeBindingLength; index++) {
        const SZrFunctionEscapeBinding *binding = &function->escapeBindings[index];
        EZrFunctionEscapeBindingKind bindingKind = (EZrFunctionEscapeBindingKind)binding->bindingKind;

        if (binding->slotOrIndex != stackSlot) {
            continue;
        }

        if ((bindingKind == ZR_FUNCTION_ESCAPE_BINDING_KIND_LOCAL ||
             bindingKind == ZR_FUNCTION_ESCAPE_BINDING_KIND_RETURN_SLOT) &&
            (binding->escapeFlags & ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN) != 0u) {
            return binding;
        }
    }

    return ZR_NULL;
}

TZrBool ZrCore_Function_ApplyReturnEscape(struct SZrState *state,
                                          const SZrFunction *function,
                                          TZrUInt32 stackSlot,
                                          const SZrTypeValue *value) {
    TZrUInt32 escapeFlags = ZR_GARBAGE_COLLECT_ESCAPE_KIND_RETURN;
    TZrUInt32 scopeDepth = ZR_GC_SCOPE_DEPTH_NONE;
    const SZrFunctionLocalVariable *localVariable;
    const SZrFunctionEscapeBinding *binding;

    if (state == ZR_NULL || function == ZR_NULL || value == ZR_NULL || !function_has_return_escape_slot(function, stackSlot)) {
        return ZR_FALSE;
    }

    localVariable = function_find_local_escape_variable(function, stackSlot);
    if (localVariable != ZR_NULL) {
        escapeFlags |= localVariable->escapeFlags;
        scopeDepth = localVariable->scopeDepth;
    } else {
        binding = function_find_return_escape_binding(function, stackSlot);
        if (binding != ZR_NULL) {
            escapeFlags |= binding->escapeFlags;
            scopeDepth = binding->scopeDepth;
        }
    }

    ZrCore_GarbageCollector_MarkValueEscaped(state,
                                             value,
                                             escapeFlags,
                                             scopeDepth,
                                             ZR_GARBAGE_COLLECT_PROMOTION_REASON_ESCAPE);
    return ZR_TRUE;
}

static TZrBool function_owns_prototypes(const SZrFunction *function) {
    return (TZrBool)(function != ZR_NULL && function->prototypeData != ZR_NULL &&
                     function->prototypeDataLength > 0u && function->prototypeCount > 0u);
}

static SZrFunction *function_from_constant(const SZrTypeValue *constant) {
    SZrRawObject *rawObject = constant->value.object;

    if ((constant->type != ZR_VALUE_TYPE_FUNCTION && constant->type != ZR_VALUE_TYPE_CLOSURE) ||
        rawObject == ZR_NULL) {
        return ZR_NULL;
    }
    if (rawObject->type == ZR_RAW_OBJECT_TYPE_FUNCTION) {
        return ZR_CAST(SZrFunction *, rawObject);
    }
    if (rawObject->type == ZR_RAW_OBJECT_TYPE_CLOSURE && !constant->isNative) {
        return ZR_CAST(SZrClosure *, rawObject)->function;
    }
    return ZR_NULL;
}

/* A function assembled before its module can name a context that owns no prototypes. Replace it here, also in
 * functions reached only through another function's constants. A valid context is kept, which ends cycles. */
static void function_adopt_prototype_context(SZrFunction *function, SZrFunction *owner) {
    if (function == ZR_NULL || function == owner || function_owns_prototypes(function) ||
        function_owns_prototypes(function->prototypeContextFunction)) {
        return;
    }

    function->prototypeContextFunction = owner;
    if (function->childFunctionList != ZR_NULL) {
        for (TZrUInt32 index = 0u; index < function->childFunctionLength; index++) {
            function_adopt_prototype_context(&function->childFunctionList[index], owner);
        }
    }
    if (function->constantValueList != ZR_NULL) {
        for (TZrUInt32 index = 0u; index < function->constantValueLength; index++) {
            function_adopt_prototype_context(function_from_constant(&function->constantValueList[index]), owner);
        }
    }
}

void ZrCore_Function_RebindConstantFunctionValuesToChildren(SZrFunction *function) {
    /* Binding identity is resolved through explicit metadata when available. */
    SZrFunction *prototypeContextFunction;

    if (function == ZR_NULL) {
        return;
    }

    prototypeContextFunction = function->prototypeContextFunction != ZR_NULL
                                       ? function->prototypeContextFunction
                                       : function;
    if (function->prototypeData != ZR_NULL &&
        function->prototypeDataLength > 0u &&
        function->prototypeCount > 0u) {
        prototypeContextFunction = function;
        function->prototypeContextFunction = function;
    }

    if (function->childFunctionList != ZR_NULL) {
        for (TZrUInt32 childIndex = 0; childIndex < function->childFunctionLength; childIndex++) {
            SZrFunction *childFunction = &function->childFunctionList[childIndex];

            childFunction->ownerFunction = function;
            childFunction->prototypeContextFunction = prototypeContextFunction;
            ZrCore_Function_RebindConstantFunctionValuesToChildren(childFunction);
        }
    }

    if (function->constantValueList == ZR_NULL || function->constantValueLength == 0) {
        return;
    }

    for (TZrUInt32 constantIndex = 0; constantIndex < function->constantValueLength; constantIndex++) {
        SZrTypeValue *constant = &function->constantValueList[constantIndex];
        SZrFunction *constantFunction = function_from_constant(constant);
        SZrRawObject *rawObject;

        if (constantFunction == ZR_NULL) {
            continue;
        }

        rawObject = constant->value.object;
        if (function_owns_prototypes(prototypeContextFunction)) {
            function_adopt_prototype_context(constantFunction, prototypeContextFunction);
        } else if (constantFunction != function &&
            constantFunction->prototypeContextFunction == ZR_NULL &&
            prototypeContextFunction != constantFunction) {
            constantFunction->prototypeContextFunction = prototypeContextFunction;
        }

        if (function->childFunctionList == ZR_NULL || function->childFunctionLength == 0) {
            continue;
        }

        TZrUInt32 aliasIndex = 0u;
        TZrBool hasDefinition;
        TZrBool hasAlias = ZrCore_Function_FindConstantChildAlias(function, constantIndex, &aliasIndex, &hasDefinition);
        if (hasDefinition && !hasAlias) continue;
        if (!hasAlias) {
            TZrUInt32 matches = 0u;
            for (TZrUInt32 childIndex = 0u; childIndex < function->childFunctionLength; childIndex++) {
                if (function_matches_inline_child(constantFunction, &function->childFunctionList[childIndex])) ++matches;
            }
            if (matches != 1u) continue;
        }
        for (TZrUInt32 childIndex = 0; childIndex < function->childFunctionLength; childIndex++) {
            SZrFunction *childFunction = &function->childFunctionList[childIndex];
            if (hasAlias ? childIndex != aliasIndex : !function_matches_inline_child(constantFunction, childFunction)) {
                continue;
            }

            if (rawObject->type == ZR_RAW_OBJECT_TYPE_FUNCTION) {
                constant->value.object = ZR_CAST_RAW_OBJECT_AS_SUPER(childFunction);
            } else if (rawObject->type == ZR_RAW_OBJECT_TYPE_CLOSURE && !constant->isNative) {
                SZrClosure *closure = ZR_CAST(SZrClosure *, rawObject);
                if (closure != ZR_NULL) {
                    closure->function = childFunction;
                }
            }
            break;
        }
    }
}

void ZrCore_Function_ClearChildOwnerLinks(SZrFunction *function) {
    if (function == ZR_NULL || function->childFunctionList == ZR_NULL || function->childFunctionLength == 0) {
        return;
    }

    for (TZrUInt32 childIndex = 0; childIndex < function->childFunctionLength; childIndex++) {
        SZrFunction *childFunction = &function->childFunctionList[childIndex];

        childFunction->ownerFunction = ZR_NULL;
        ZrCore_Function_ClearChildOwnerLinks(childFunction);
    }
}

TZrBool ZrCore_Function_ValidateCreateClosureTargetsInChildGraph(const SZrFunction *function) {
    return function_validate_create_closure_targets_in_child_graph_recursive(function);
}

static void function_reset_to_tombstone(SZrFunction *function) {
    if (function == ZR_NULL) {
        return;
    }

    ZrCore_Function_ForgetIrOwnersAfterMove(function);
    function->instructionsList = ZR_NULL;
    function->instructionsLength = 0;
    function->instructionsVerified = ZR_FALSE;
    function->childFunctionList = ZR_NULL;
    function->childFunctionLength = 0;
    function->childFunctionGraphIsBorrowed = ZR_FALSE;
    function->ownerFunction = ZR_NULL;
    function->constantValueList = ZR_NULL;
    function->constantValueLength = 0;
    function->localVariableList = ZR_NULL;
    function->localVariableLength = 0;
    function->closureValueList = ZR_NULL;
    function->closureValueLength = 0;
    function->executionLocationInfoList = ZR_NULL;
    function->executionLocationInfoLength = 0;
    function->lineInSourceList = ZR_NULL;
    function->catchClauseList = ZR_NULL;
    function->catchClauseCount = 0;
    function->exceptionHandlerList = ZR_NULL;
    function->exceptionHandlerCount = 0;
    function->exportedVariables = ZR_NULL;
    function->exportedVariableLength = 0;
    function->typedExportedSymbols = ZR_NULL;
    function->typedExportedSymbolLength = 0;
    function->typedLocalBindings = ZR_NULL;
    function->typedLocalBindingLength = 0;
    function->typedClosureBindings = ZR_NULL;
    function->typedClosureBindingLength = 0;
    function->schedulerSourceFacts = ZR_NULL;
    function->schedulerSourceFactLength = 0;
    function->metadataTokenRecords = ZR_NULL;
    function->metadataTokenRecordLength = 0;
    function->moduleMetadataTokenRecords = ZR_NULL;
    function->moduleMetadataTokenRecordLength = 0;
    function->signatureBlobHeap = ZR_NULL;
    function->signatureBlobHeapLength = 0;
    function->metadataStringHeap = ZR_NULL;
    function->metadataStringHeapLength = 0;
    function->moduleSignatureHash = 0;
    function->moduleVersion = ZR_NULL;
    function->staticImports = ZR_NULL;
    function->staticImportLength = 0;
    function->moduleEntryEffects = ZR_NULL;
    function->moduleEntryEffectLength = 0;
    function->exportedCallableSummaries = ZR_NULL;
    function->exportedCallableSummaryLength = 0;
    function->topLevelCallableBindings = ZR_NULL;
    function->topLevelCallableBindingLength = 0;
    function->parameterMetadata = ZR_NULL;
    function->parameterMetadataCount = 0;
    function->hasCallableReturnType = ZR_FALSE;
    ZrCore_Memory_RawSet(&function->callableReturnType, 0, sizeof(function->callableReturnType));
    function->callableReturnType.baseType = ZR_VALUE_TYPE_OBJECT;
    function->callableReturnType.elementBaseType = ZR_VALUE_TYPE_OBJECT;
    function->compileTimeFunctionInfos = ZR_NULL;
    function->compileTimeFunctionInfoLength = 0;
    function->compileTimeVariableInfos = ZR_NULL;
    function->compileTimeVariableInfoLength = 0;
    function->escapeBindings = ZR_NULL;
    function->escapeBindingLength = 0;
    function->returnEscapeSlots = ZR_NULL;
    function->returnEscapeSlotCount = 0;
    function->decoratorNames = ZR_NULL;
    function->decoratorCount = 0;
    function->memberEntries = ZR_NULL;
    function->memberEntryLength = 0;
    function->prototypeData = ZR_NULL;
    function->prototypeDataLength = 0;
    function->prototypeCount = 0;
    function->semIrTypeTable = ZR_NULL;
    function->semIrTypeTableLength = 0;
    function->semIrOwnershipTable = ZR_NULL;
    function->semIrOwnershipTableLength = 0;
    function->semIrEffectTable = ZR_NULL;
    function->semIrEffectTableLength = 0;
    function->semIrBlockTable = ZR_NULL;
    function->semIrBlockTableLength = 0;
    function->semIrInstructions = ZR_NULL;
    function->semIrInstructionLength = 0;
    function->semIrDeoptTable = ZR_NULL;
    function->semIrDeoptTableLength = 0;
    function->callSiteCaches = ZR_NULL;
    function->callSiteCacheLength = 0;
    function->callBindingGeneration = 0u;
    function->callBindingInstructionMap = ZR_NULL;
    function->callBindingInstructionMapLength = 0u;
    ZrCore_Memory_RawSet(&function->sourceCallableIdentity, 0, sizeof(function->sourceCallableIdentity));
    function->hasSourceCallableIdentity = ZR_FALSE;
    function->prototypeInstances = ZR_NULL;
    function->prototypeInstancesLength = 0;
    function->functionName = ZR_NULL;
    function->sourceCodeList = ZR_NULL;
    function->sourceHash = ZR_NULL;
    function->hasDecoratorMetadata = ZR_FALSE;
    ZrCore_Value_ResetAsNull(&function->decoratorMetadataValue);
    function->parameterCount = 0;
    function->hasVariableArguments = ZR_FALSE;
    function->stackSize = 0;
    function->vmEntryClearStackSizePlusOne = 0;
    function->frameByteSize = 0;
    function->frameByteAlign = 0;
    function->frameSlotLayoutLength = 0;
    function->frameSlotLayouts = ZR_NULL;
    function->frameGcSummaryLayouts = ZR_NULL;
    function->frameGcSlotBitmap = ZR_NULL;
    function->frameGcSummaryLength = 0u;
    function->frameGcSummaryByteSize = 0u;
    function->frameGcFirstSlot = 0u;
    function->frameGcEndSlot = 0u;
    function->frameGcSummaryValid = ZR_FALSE;
    function->frameGcLayoutsPresent = ZR_FALSE;
    function->frameGcInlineLayoutsPresent = ZR_FALSE;
    function->prototypeFrameTypeLayouts = ZR_NULL;
    function->prototypeFrameTypeLayoutFields = ZR_NULL;
    function->prototypeFrameTypeLayoutStates = ZR_NULL;
    function->prototypeFrameTypeLayoutRegistry = ZR_NULL;
    function->prototypeFrameFieldCaches = ZR_NULL;
    function->prototypeFrameTypeLayoutLength = 0;
    function->prototypeFrameTypeLayoutFieldCount = 0;
    function->prototypeFrameTypeLayoutFieldCapacity = 0;
    function->prototypeContextFunction = ZR_NULL;
    function->metadataCodeRegistration = ZR_NULL;
    function->metadataTypeLayoutCount = 0;
    function->metadataGcDescriptorCount = 0;
    function->moduleMetadataBindings = ZR_NULL;
    function->moduleMetadataBindingLength = 0;
    function->moduleMetadataBindingCapacity = 0;
    function->nativeImportContracts = ZR_NULL;
    function->nativeImportContractLength = 0;
    function->directValueParameterCountPlusOne = 0;
    function->directValueParameterScanLength = 0;
    function->directValueFrameSlotCountPlusOne = 0;
    function->generatedFrameSlotCountPlusOne = 0;
    function->testManifestData = ZR_NULL;
    function->testManifestDataLength = 0;
    function->lineInSourceStart = 0;
    function->lineInSourceEnd = 0;
    function->cachedStatelessClosure = ZR_NULL;
    function->cachedNativeClosure = ZR_NULL;
}

void ZrCore_Function_CopyToInline(SZrFunction *destination, const SZrFunction *source) {
    *destination = *source;
    /* The moved function has a new address and must be queued independently
     * of a source that may already be gray in an active collection. */
    destination->super.garbageCollectMark.status = ZR_GARBAGE_COLLECT_INCREMENTAL_OBJECT_STATUS_INITED;
    destination->super.garbageCollectMark.minorScanEpoch = 0u;
    destination->super.gcList = ZR_NULL;
    /* Registry slots and reference counts belong to the original allocation. */
    destination->super.garbageCollectMark.temporaryRootRefCount = 0;
    destination->super.garbageCollectMark.nativeCallPinRefCount = 0;
    destination->super.garbageCollectMark.explicitIgnoredRoot = ZR_FALSE;
    destination->super.garbageCollectMark.nativeCallOwnsPinKind = ZR_FALSE;
    destination->super.garbageCollectMark.ignoredRegistryIndex = ZR_MAX_SIZE;
    destination->hostRootOwner = ZR_NULL;
}

void ZrCore_Function_DetachOwnedBuffers(SZrFunction *function) {
    function_reset_to_tombstone(function);
}

const SZrFunctionSchedulerSourceFact *ZrCore_Function_FindSchedulerSourceFact(
        const SZrFunction *function,
        TZrUInt32 schedulerTypeId) {
    if (function == ZR_NULL || function->schedulerSourceFacts == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrUInt32 index = 0u; index < function->schedulerSourceFactLength; ++index) {
        const SZrFunctionSchedulerSourceFact *fact = &function->schedulerSourceFacts[index];

        if (schedulerTypeId == 0u || fact->schedulerTypeId == schedulerTypeId) {
            return fact;
        }
    }
    return ZR_NULL;
}

TZrBool ZrCore_Function_AcquireHostRoot(SZrState *state, SZrFunction *function) {
    SZrGcRootLease root = {ZR_NULL};
    if (state == ZR_NULL || function == ZR_NULL) return ZR_FALSE;
    if (function->hostRootOwner == function) return ZR_TRUE;
    if (!ZrCore_Gc_RootLeaseAcquire(state, &function->super, &root)) return ZR_FALSE;
    function->hostRootOwner = function;
    return ZR_TRUE;
}

void ZrCore_Function_ReleaseHostRoot(SZrState *state, SZrFunction *function) {
    SZrGcRootLease root;
    if (state == ZR_NULL || function == ZR_NULL || function->hostRootOwner != function) return;
    root.object = &function->super;
    function->hostRootOwner = ZR_NULL;
    ZrCore_Gc_RootLeaseRelease(state->global, &root);
}

void ZrCore_Function_Free(struct SZrState *state, SZrFunction *function) {
    SZrGlobalState *global = state->global;
    ZR_ASSERT(function != ZR_NULL);
    if (function_held_by_other_domain(state, function)) {
        return;
    }
    ZrCore_Function_ReleaseIrOwners(function);
    free(function->frameGcSlotBitmap);
    function->frameGcSlotBitmap = ZR_NULL;
#define ZR_FUNCTION_FREE_METADATA_PARAMETERS(PARAMETERS, COUNT)                                                      \
    do {                                                                                                             \
        if ((PARAMETERS) != ZR_NULL && (COUNT) > 0) {                                                                \
            for (TZrUInt32 metadataIndex = 0; metadataIndex < (COUNT); metadataIndex++) {                           \
                if ((PARAMETERS)[metadataIndex].decoratorNames != ZR_NULL &&                                         \
                    (PARAMETERS)[metadataIndex].decoratorCount > 0) {                                                \
                    ZrCore_Memory_RawFreeWithType(global,                                                            \
                                                  (PARAMETERS)[metadataIndex].decoratorNames,                        \
                                                  sizeof(SZrString *) * (PARAMETERS)[metadataIndex].decoratorCount,  \
                                                  ZR_MEMORY_NATIVE_TYPE_FUNCTION);                                   \
                }                                                                                                    \
            }                                                                                                        \
            ZrCore_Memory_RawFreeWithType(global,                                                                    \
                                          (PARAMETERS),                                                              \
                                          sizeof(SZrFunctionMetadataParameter) * (COUNT),                            \
                                          ZR_MEMORY_NATIVE_TYPE_FUNCTION);                                           \
        }                                                                                                            \
    } while (0)

    /* The closure is a peer GC object and may already have been reclaimed
     * during collector shutdown. Only clear this function's borrowed cache. */
    function->cachedStatelessClosure = ZR_NULL;
    function->cachedNativeClosure = ZR_NULL;
    if (!function->childFunctionGraphIsBorrowed &&
        function->childFunctionList != ZR_NULL &&
        function->childFunctionLength > 0) {
        for (TZrUInt32 childIndex = 0; childIndex < function->childFunctionLength; childIndex++) {
            ZrCore_Function_Free(state, &function->childFunctionList[childIndex]);
        }
    }
    ZrCore_Function_FreePrototypeFrameTypeLayoutCache(state, function);
    if (function->instructionsList != ZR_NULL && function->instructionsLength > 0) {
        ZR_MEMORY_RAW_FREE_LIST(global, function->instructionsList, function->instructionsLength);
    }
    if (function->childFunctionList != ZR_NULL && function->childFunctionLength > 0) {
        garbage_collector_forget_child_functions(state, function->childFunctionList, function->childFunctionLength);
        ZR_MEMORY_RAW_FREE_LIST(global, function->childFunctionList, function->childFunctionLength);
    }
    if (function->constantValueList != ZR_NULL && function->constantValueLength > 0) {
        ZR_MEMORY_RAW_FREE_LIST(global, function->constantValueList, function->constantValueLength);
    }
    if (function->localVariableList != ZR_NULL && function->localVariableLength > 0) {
        ZR_MEMORY_RAW_FREE_LIST(global, function->localVariableList, function->localVariableLength);
    }
    if (function->frameSlotLayouts != ZR_NULL && function->frameSlotLayoutLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->frameSlotLayouts,
                                      sizeof(SZrFunctionFrameSlotLayout) * function->frameSlotLayoutLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->closureValueList != ZR_NULL && function->closureValueLength > 0) {
        ZR_MEMORY_RAW_FREE_LIST(global, function->closureValueList, function->closureValueLength);
    }
    if (function->executionLocationInfoList != ZR_NULL && function->executionLocationInfoLength > 0) {
        ZR_MEMORY_RAW_FREE_LIST(global, function->executionLocationInfoList, function->executionLocationInfoLength);
    }
    if (function->lineInSourceList != ZR_NULL && function->instructionsLength > 0) {
        ZR_MEMORY_RAW_FREE_LIST(global, function->lineInSourceList, function->instructionsLength);
    }
    if (function->catchClauseList != ZR_NULL && function->catchClauseCount > 0) {
        ZR_MEMORY_RAW_FREE_LIST(global, function->catchClauseList, function->catchClauseCount);
    }
    if (function->exceptionHandlerList != ZR_NULL && function->exceptionHandlerCount > 0) {
        ZR_MEMORY_RAW_FREE_LIST(global, function->exceptionHandlerList, function->exceptionHandlerCount);
    }
    if (function->exportedVariables != ZR_NULL && function->exportedVariableLength > 0) {
        ZR_MEMORY_RAW_FREE_LIST(global, function->exportedVariables, function->exportedVariableLength);
    }
    if (function->typedExportedSymbols != ZR_NULL && function->typedExportedSymbolLength > 0) {
        for (TZrUInt32 i = 0; i < function->typedExportedSymbolLength; i++) {
            SZrFunctionTypedExportSymbol *symbol = &function->typedExportedSymbols[i];
            if (symbol->parameterTypes != ZR_NULL && symbol->parameterCount > 0) {
                ZrCore_Memory_RawFreeWithType(global,
                                              symbol->parameterTypes,
                                              sizeof(SZrFunctionTypedTypeRef) * symbol->parameterCount,
                                              ZR_MEMORY_NATIVE_TYPE_FUNCTION);
            }
            if (symbol->genericParameters != ZR_NULL && symbol->genericParameterCount > 0) {
                for (TZrUInt32 genericIndex = 0;
                     genericIndex < symbol->genericParameterCount;
                     genericIndex++) {
                    SZrFunctionTypedGenericParameter *parameter =
                            &symbol->genericParameters[genericIndex];
                    if (parameter->constraintTypeNames != ZR_NULL &&
                        parameter->constraintTypeCount > 0) {
                        ZrCore_Memory_RawFreeWithType(
                                global,
                                parameter->constraintTypeNames,
                                sizeof(SZrString *) * parameter->constraintTypeCount,
                                ZR_MEMORY_NATIVE_TYPE_FUNCTION);
                    }
                }
                ZrCore_Memory_RawFreeWithType(global,
                                              symbol->genericParameters,
                                              sizeof(SZrFunctionTypedGenericParameter) *
                                                      symbol->genericParameterCount,
                                              ZR_MEMORY_NATIVE_TYPE_FUNCTION);
            }
        }
        ZrCore_Memory_RawFreeWithType(global,
                                      function->typedExportedSymbols,
                                      sizeof(SZrFunctionTypedExportSymbol) * function->typedExportedSymbolLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->typedLocalBindings != ZR_NULL && function->typedLocalBindingLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->typedLocalBindings,
                                      sizeof(SZrFunctionTypedLocalBinding) * function->typedLocalBindingLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->typedClosureBindings != ZR_NULL && function->typedClosureBindingLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->typedClosureBindings,
                                      sizeof(SZrFunctionTypedClosureBinding) * function->typedClosureBindingLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->schedulerSourceFacts != ZR_NULL && function->schedulerSourceFactLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->schedulerSourceFacts,
                                      sizeof(SZrFunctionSchedulerSourceFact) * function->schedulerSourceFactLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->metadataTokenRecords != ZR_NULL && function->metadataTokenRecordLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->metadataTokenRecords,
                                      sizeof(SZrMetadataTokenRecord) * function->metadataTokenRecordLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->moduleMetadataTokenRecords != ZR_NULL && function->moduleMetadataTokenRecordLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->moduleMetadataTokenRecords,
                                      sizeof(SZrMetadataTokenRecord) * function->moduleMetadataTokenRecordLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->signatureBlobHeap != ZR_NULL && function->signatureBlobHeapLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->signatureBlobHeap,
                                      function->signatureBlobHeapLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->metadataStringHeap != ZR_NULL && function->metadataStringHeapLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->metadataStringHeap,
                                      sizeof(SZrMetadataStringHeapEntry) * function->metadataStringHeapLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->moduleMetadataBindings != ZR_NULL && function->moduleMetadataBindingCapacity > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->moduleMetadataBindings,
                                      sizeof(SZrMetadataTokenBinding) * function->moduleMetadataBindingCapacity,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->nativeImportContracts != ZR_NULL && function->nativeImportContractLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->nativeImportContracts,
                                      sizeof(SZrNativeImportContract) * function->nativeImportContractLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->testManifestData != ZR_NULL && function->testManifestDataLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->testManifestData,
                                      function->testManifestDataLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->staticImports != ZR_NULL && function->staticImportLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->staticImports,
                                      sizeof(SZrString *) * function->staticImportLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->moduleEntryEffects != ZR_NULL && function->moduleEntryEffectLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->moduleEntryEffects,
                                      sizeof(SZrFunctionModuleEffect) * function->moduleEntryEffectLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->exportedCallableSummaries != ZR_NULL && function->exportedCallableSummaryLength > 0) {
        for (TZrUInt32 i = 0; i < function->exportedCallableSummaryLength; i++) {
            SZrFunctionCallableSummary *summary = &function->exportedCallableSummaries[i];
            if (summary->effects != ZR_NULL && summary->effectCount > 0) {
                ZrCore_Memory_RawFreeWithType(global,
                                              summary->effects,
                                              sizeof(SZrFunctionModuleEffect) * summary->effectCount,
                                              ZR_MEMORY_NATIVE_TYPE_FUNCTION);
            }
        }
        ZrCore_Memory_RawFreeWithType(global,
                                      function->exportedCallableSummaries,
                                      sizeof(SZrFunctionCallableSummary) * function->exportedCallableSummaryLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->topLevelCallableBindings != ZR_NULL && function->topLevelCallableBindingLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->topLevelCallableBindings,
                                      sizeof(SZrFunctionTopLevelCallableBinding) * function->topLevelCallableBindingLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    ZR_FUNCTION_FREE_METADATA_PARAMETERS(function->parameterMetadata, function->parameterMetadataCount);
    if (function->compileTimeFunctionInfos != ZR_NULL && function->compileTimeFunctionInfoLength > 0) {
        for (TZrUInt32 i = 0; i < function->compileTimeFunctionInfoLength; i++) {
            SZrFunctionCompileTimeFunctionInfo *info = &function->compileTimeFunctionInfos[i];
            ZR_FUNCTION_FREE_METADATA_PARAMETERS(info->parameters, info->parameterCount);
        }
        ZrCore_Memory_RawFreeWithType(global,
                                      function->compileTimeFunctionInfos,
                                      sizeof(SZrFunctionCompileTimeFunctionInfo) * function->compileTimeFunctionInfoLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->compileTimeVariableInfos != ZR_NULL && function->compileTimeVariableInfoLength > 0) {
        for (TZrUInt32 i = 0; i < function->compileTimeVariableInfoLength; i++) {
            SZrFunctionCompileTimeVariableInfo *info = &function->compileTimeVariableInfos[i];
            if (info->pathBindings != ZR_NULL && info->pathBindingCount > 0) {
                ZrCore_Memory_RawFreeWithType(global,
                                              info->pathBindings,
                                              sizeof(SZrFunctionCompileTimePathBinding) * info->pathBindingCount,
                                              ZR_MEMORY_NATIVE_TYPE_FUNCTION);
            }
        }
        ZrCore_Memory_RawFreeWithType(global,
                                      function->compileTimeVariableInfos,
                                      sizeof(SZrFunctionCompileTimeVariableInfo) * function->compileTimeVariableInfoLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->escapeBindings != ZR_NULL && function->escapeBindingLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->escapeBindings,
                                      sizeof(SZrFunctionEscapeBinding) * function->escapeBindingLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->returnEscapeSlots != ZR_NULL && function->returnEscapeSlotCount > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->returnEscapeSlots,
                                      sizeof(TZrUInt32) * function->returnEscapeSlotCount,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->decoratorNames != ZR_NULL && function->decoratorCount > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->decoratorNames,
                                      sizeof(SZrString *) * function->decoratorCount,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->memberEntries != ZR_NULL && function->memberEntryLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->memberEntries,
                                      sizeof(SZrFunctionMemberEntry) * function->memberEntryLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->prototypeData != ZR_NULL && function->prototypeDataLength > 0) {
        ZrCore_Memory_RawFreeWithType(global, function->prototypeData, function->prototypeDataLength, ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->semIrTypeTable != ZR_NULL && function->semIrTypeTableLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->semIrTypeTable,
                                      sizeof(SZrFunctionTypedTypeRef) * function->semIrTypeTableLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->semIrOwnershipTable != ZR_NULL && function->semIrOwnershipTableLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->semIrOwnershipTable,
                                      sizeof(SZrSemIrOwnershipEntry) * function->semIrOwnershipTableLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->semIrEffectTable != ZR_NULL && function->semIrEffectTableLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->semIrEffectTable,
                                      sizeof(SZrSemIrEffectEntry) * function->semIrEffectTableLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->semIrBlockTable != ZR_NULL && function->semIrBlockTableLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->semIrBlockTable,
                                      sizeof(SZrSemIrBlockEntry) * function->semIrBlockTableLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->semIrInstructions != ZR_NULL && function->semIrInstructionLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->semIrInstructions,
                                      sizeof(SZrSemIrInstruction) * function->semIrInstructionLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->semIrDeoptTable != ZR_NULL && function->semIrDeoptTableLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->semIrDeoptTable,
                                      sizeof(SZrSemIrDeoptEntry) * function->semIrDeoptTableLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->callBindingInstructionMap != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(global, function->callBindingInstructionMap,
                sizeof(TZrUInt32) * function->callBindingInstructionMapLength, ZR_MEMORY_NATIVE_TYPE_FUNCTION);
        function->callBindingInstructionMap = ZR_NULL;
        function->callBindingInstructionMapLength = 0u;
    }
    if (function->callSiteCaches != ZR_NULL && function->callSiteCacheLength > 0) {
        ZrCore_Memory_RawFreeWithType(global,
                                      function->callSiteCaches,
                                      sizeof(SZrFunctionCallSiteCacheEntry) * function->callSiteCacheLength,
                                      ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
    if (function->prototypeInstances != ZR_NULL && function->prototypeInstancesLength > 0) {
        ZrCore_Memory_RawFree(global,
                              function->prototypeInstances,
                              sizeof(SZrObjectPrototype *) * function->prototypeInstancesLength);
        function->prototypeInstances = ZR_NULL;
        function->prototypeInstancesLength = 0u;
    }
    // The prototype objects are GC-managed; only their raw pointer storage is owned here.
    // Reset the function to a GC-safe tombstone because the raw object itself
    // stays on the GC list until the collector later reclaims it.
    ZrCore_Function_ReleaseHostRoot(state, function);
    function->hostRootOwner = ZR_NULL;
    function_reset_to_tombstone(function);

    // ZrCore_Memory_RawFreeWithType(global, function, sizeof(SZrFunction), ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    // function is object, gc free it automatically.
#undef ZR_FUNCTION_FREE_METADATA_PARAMETERS
}

SZrString *ZrCore_Function_GetLocalVariableName(SZrFunction *function, TZrUInt32 index, TZrUInt32 programCounter) {
    for (TZrUInt32 i = 0;
         i < function->localVariableLength && function->localVariableList[i].offsetActivate <= programCounter; i++) {
        SZrFunctionLocalVariable *local = &function->localVariableList[i];
        if (programCounter < local->offsetDead && local->stackSlot == index) {
            return local->name;
        }
    }
    return ZR_NULL;
}

void ZrCore_Function_CheckNativeStack(struct SZrState *state) {
    const TZrSize errorHandlerGuardThreshold =
            (ZR_VM_MAX_NATIVE_CALL_STACK / ZR_NATIVE_CALL_STACK_ERROR_HANDLER_GUARD_DIVISOR) *
            ZR_NATIVE_CALL_STACK_ERROR_HANDLER_GUARD_MULTIPLIER;

    if (state->nestedNativeCalls == ZR_VM_MAX_NATIVE_CALL_STACK) {
        ZrCore_Debug_RunError(state, "C stack overflow");
    } else if (state->nestedNativeCalls >= errorHandlerGuardThreshold) {
        ZrCore_Debug_ErrorWhenHandlingError(state);
    }
}

TZrStackValuePointer ZrCore_Function_CheckStackAndGc(struct SZrState *state, TZrSize size,
                                               TZrStackValuePointer stackPointer) {
    if (ZR_UNLIKELY(state->stackTail.valuePointer - stackPointer < (TZrMemoryOffset) size)) {
        TZrMemoryOffset relative = ZrCore_Stack_SavePointerAsOffset(state, stackPointer);
        TZrSize requiredSize = (TZrSize) (stackPointer - state->stackBase.valuePointer) + size;
        // todo: check gc
        ZrCore_Stack_GrowTo(state, requiredSize, ZR_TRUE);
        TZrStackValuePointer restoredStackPointer = ZrCore_Stack_LoadOffsetToPointer(state, relative);
        return restoredStackPointer;
    }
    return stackPointer;
}

TZrStackValuePointer ZrCore_Function_ReserveScratchSlots(struct SZrState *state,
                                                   TZrSize size,
                                                   TZrStackValuePointer scratchBase) {
    if (state == ZR_NULL || scratchBase == ZR_NULL || size == 0) {
        return scratchBase;
    }

    scratchBase = ZrCore_Function_CheckStackAndGc(state, size, scratchBase);
    if (scratchBase == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize index = 0; index < size; index++) {
        function_reset_value_slot_for_overwrite_no_profile(state, ZrCore_Stack_GetValue(scratchBase + index));
    }

    return scratchBase;
}

static ZR_FORCE_INLINE void function_call_internal_to_destination(struct SZrState *state,
                                                                  TZrStackValuePointer stackPointer,
                                                                  TZrSize resultCount,
                                                                  TZrUInt32 callIncremental,
                                                                  TZrBool isYield,
                                                                  TZrStackValuePointer returnDestination,
                                                                  FZrNativeFunction resolvedNative,
                                                                  TZrStackValuePointer argumentSourceFrameBase,
                                                                  TZrUInt32 argumentSourceStartSlot) {
    if (ZR_UNLIKELY(state->executionBudget != ZR_NULL) && !ZrCore_ExecutionBudget_Poll(state, ZR_FALSE)) {
        return;
    }
    state->nestedNativeCalls += callIncremental;
    state->nestedNativeCallYieldFlag += isYield ? 1 : 0;
    if (ZR_UNLIKELY(state->nestedNativeCalls >= ZR_VM_MAX_NATIVE_CALL_STACK)) {
        ZrCore_Function_CheckStack(state, 0, stackPointer);
        ZrCore_Function_CheckNativeStack(state);
    }
    SZrCallInfo *callInfo;
    if (argumentSourceFrameBase != ZR_NULL) {
        SZrTypeValue *callable = ZrCore_Stack_GetValue(stackPointer);
        callInfo = callable->isNative
                ? ZrCore_Function_PreCallKnownNativeValueWithArgumentSource(state, stackPointer, callable, resultCount,
                          returnDestination, argumentSourceFrameBase, argumentSourceStartSlot)
                : ZrCore_Function_PreCallKnownVmValueWithArgumentSource(state, stackPointer, callable, resultCount,
                          returnDestination, argumentSourceFrameBase, argumentSourceStartSlot);
    } else if (resolvedNative != ZR_NULL) {
        callInfo = ZrCore_Function_PreCallResolvedNativeFunction(
                state, stackPointer, resolvedNative, resultCount, returnDestination);
    } else {
        callInfo = ZrCore_Function_PreCall(state, stackPointer, resultCount, returnDestination);
    }
    if (callInfo != ZR_NULL) {
        callInfo->callStatus = ZR_CALL_STATUS_CREATE_FRAME;
        ZrCore_Execute(state, callInfo);
    }
    state->nestedNativeCallYieldFlag -= isYield ? 1 : 0;
    state->nestedNativeCalls -= callIncremental;
}

static ZR_FORCE_INLINE void function_call_internal(struct SZrState *state, TZrStackValuePointer stackPointer,
                                                   TZrSize resultCount, TZrUInt32 callIncremental, TZrBool isYield) {
    function_call_internal_to_destination(state, stackPointer, resultCount, callIncremental, isYield, ZR_NULL, ZR_NULL,
                                          ZR_NULL, 0u);
}

static ZR_FORCE_INLINE SZrCallInfo *function_pre_call_known_or_generic(SZrState *state,
                                                                       TZrStackValuePointer stackPointer,
                                                                       const SZrTypeValue *knownCallable,
                                                                       TZrSize resultCount) {
    SZrTypeValue *stackCallable = ZrCore_Stack_GetValueNoProfile(stackPointer);

    if (knownCallable != ZR_NULL) {
        if (knownCallable->isNative) {
            switch (knownCallable->type) {
                case ZR_VALUE_TYPE_FUNCTION:
                case ZR_VALUE_TYPE_CLOSURE:
                case ZR_VALUE_TYPE_NATIVE_POINTER:
                    return ZrCore_Function_PreCallKnownNativeValue(
                            state,
                            stackPointer,
                            ZR_CAST(SZrTypeValue *, knownCallable),
                            resultCount,
                            ZR_NULL);
                default:
                    break;
            }
        } else {
            switch (knownCallable->type) {
                case ZR_VALUE_TYPE_FUNCTION:
                case ZR_VALUE_TYPE_CLOSURE:
                    return ZrCore_Function_PreCallKnownVmValue(
                            state,
                            stackPointer,
                            stackCallable != ZR_NULL ? stackCallable : ZR_CAST(SZrTypeValue *, knownCallable),
                            resultCount,
                            ZR_NULL);
                default:
                    break;
            }
        }
    }

    return ZrCore_Function_PreCall(state, stackPointer, resultCount, ZR_NULL);
}

static ZR_FORCE_INLINE void function_call_internal_known(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        const SZrTypeValue *knownCallable,
        TZrSize resultCount,
        TZrUInt32 callIncremental,
        TZrBool isYield,
        const SZrTypeValue *interpreterGenericContext,
        const SZrTypeValue *interpreterGenericMethodContext) {
    if (ZR_UNLIKELY(state->executionBudget != ZR_NULL) && !ZrCore_ExecutionBudget_Poll(state, ZR_FALSE)) {
        return;
    }
    state->nestedNativeCalls += callIncremental;
    state->nestedNativeCallYieldFlag += isYield ? 1 : 0;
    if (ZR_UNLIKELY(state->nestedNativeCalls >= ZR_VM_MAX_NATIVE_CALL_STACK)) {
        ZrCore_Function_CheckStack(state, 0, stackPointer);
        ZrCore_Function_CheckNativeStack(state);
    }

    {
        SZrCallInfo *callInfo = function_pre_call_known_or_generic(state, stackPointer, knownCallable, resultCount);
        if (callInfo != ZR_NULL) {
            if (interpreterGenericContext != ZR_NULL) {
                ZR_ASSERT(!ZrCore_CallInfo_IsNative(callInfo));
                ZR_ASSERT(interpreterGenericContext->type == ZR_VALUE_TYPE_OBJECT);
                ZrCore_Value_CopyNoProfile(
                        state,
                        &callInfo->interpreterGenericContext,
                        interpreterGenericContext);
            }
            if (interpreterGenericMethodContext != ZR_NULL) {
                ZR_ASSERT(!ZrCore_CallInfo_IsNative(callInfo));
                ZR_ASSERT(interpreterGenericMethodContext->type == ZR_VALUE_TYPE_OBJECT);
                ZrCore_Value_CopyNoProfile(
                        state,
                        &callInfo->interpreterGenericMethodContext,
                        interpreterGenericMethodContext);
            }
            callInfo->callStatus = ZR_CALL_STATUS_CREATE_FRAME;
            ZrCore_Execute(state, callInfo);
        }
    }

    state->nestedNativeCallYieldFlag -= isYield ? 1 : 0;
    state->nestedNativeCalls -= callIncremental;
}

void ZrCore_Function_Call(struct SZrState *state, TZrStackValuePointer stackPointer, TZrSize resultCount) {
    function_call_internal(state, stackPointer, resultCount, 1, ZR_FALSE);
}

void ZrCore_Function_CallResolvedNative(struct SZrState *state, TZrStackValuePointer stackPointer,
                                       TZrSize resultCount, FZrNativeFunction nativeFunction) {
    ZR_ASSERT(nativeFunction != ZR_NULL);
    function_call_internal_to_destination(state, stackPointer, resultCount, 1, ZR_FALSE, ZR_NULL, nativeFunction, ZR_NULL, 0u);
}

void ZrCore_Function_CallWithArgumentSource(struct SZrState *state, TZrStackValuePointer stackPointer,
                                           TZrSize resultCount, TZrStackValuePointer argumentSourceFrameBase,
                                           TZrUInt32 argumentSourceStartSlot) {
    const SZrTypeValue *callable = ZrCore_Stack_GetValue(stackPointer);
    TZrBool isFunction = (TZrBool)(callable->type == ZR_VALUE_TYPE_FUNCTION ||
                                   callable->type == ZR_VALUE_TYPE_CLOSURE ||
                                   (callable->isNative && callable->type == ZR_VALUE_TYPE_NATIVE_POINTER));

    /* Anything else goes through @call lookup, which rewrites the window. */
    function_call_internal_to_destination(state, stackPointer, resultCount, 1, ZR_FALSE, ZR_NULL, ZR_NULL,
                                          isFunction ? argumentSourceFrameBase : ZR_NULL, argumentSourceStartSlot);
}

void ZrCore_Function_CallWithoutYield(struct SZrState *state, TZrStackValuePointer stackPointer, TZrSize resultCount) {
    function_call_internal(state, stackPointer, resultCount, 1, ZR_TRUE);
}

void ZrCore_Function_CallWithoutYieldToDestination(struct SZrState *state,
                                                   TZrStackValuePointer stackPointer,
                                                   TZrSize resultCount,
                                                   TZrStackValuePointer returnDestination) {
    function_call_internal_to_destination(state, stackPointer, resultCount, 1, ZR_TRUE, returnDestination, ZR_NULL,
                                          ZR_NULL, 0u);
}

void ZrCore_Function_StackAnchorInit(struct SZrState *state,
                               TZrStackValuePointer stackPointer,
                               SZrFunctionStackAnchor *anchor) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(anchor != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    anchor->offset = function_save_stack_pointer_offset_fast(state, stackPointer);
}

TZrStackValuePointer ZrCore_Function_StackAnchorRestore(struct SZrState *state,
                                                  const SZrFunctionStackAnchor *anchor) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(anchor != ZR_NULL);
    return function_restore_stack_pointer_offset_fast(state, anchor->offset);
}

TZrStackValuePointer ZrCore_Function_CheckStackAndAnchor(struct SZrState *state,
                                                   TZrSize size,
                                                   TZrStackValuePointer checkPointer,
                                                   TZrStackValuePointer stackPointer,
                                                   SZrFunctionStackAnchor *anchor) {
    TZrStackValuePointer effectiveCheckPointer;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(anchor != ZR_NULL);
    effectiveCheckPointer = checkPointer != ZR_NULL ? checkPointer : stackPointer;
    ZrCore_Function_StackAnchorInit(state, stackPointer, anchor);
    ZrCore_Function_CheckStackAndGc(state, size, effectiveCheckPointer);
    return ZrCore_Function_StackAnchorRestore(state, anchor);
}

TZrStackValuePointer ZrCore_Function_CallAndRestore(struct SZrState *state,
                                              TZrStackValuePointer stackPointer,
                                              TZrSize resultCount) {
    SZrFunctionStackAnchor anchor;

    if (state == ZR_NULL || stackPointer == ZR_NULL) {
        return stackPointer;
    }

    ZrCore_Function_StackAnchorInit(state, stackPointer, &anchor);
    return ZrCore_Function_CallAndRestoreAnchor(state, &anchor, resultCount);
}

TZrStackValuePointer ZrCore_Function_CallWithoutYieldAndRestore(struct SZrState *state,
                                                           TZrStackValuePointer stackPointer,
                                                           TZrSize resultCount) {
    SZrFunctionStackAnchor anchor;

    if (state == ZR_NULL || stackPointer == ZR_NULL) {
        return stackPointer;
    }

    ZrCore_Function_StackAnchorInit(state, stackPointer, &anchor);
    return ZrCore_Function_CallWithoutYieldAndRestoreAnchor(state, &anchor, resultCount);
}

TZrStackValuePointer ZrCore_Function_CallWithoutYieldAndRestoreWithReturnDestination(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination) {
    SZrFunctionStackAnchor anchor;
    SZrFunctionStackAnchor returnDestinationAnchor;
    TZrBool hasReturnDestination = returnDestination != ZR_NULL;

    if (state == ZR_NULL || stackPointer == ZR_NULL) {
        return stackPointer;
    }

    ZrCore_Function_StackAnchorInit(state, stackPointer, &anchor);
    if (hasReturnDestination) {
        ZrCore_Function_StackAnchorInit(state, returnDestination, &returnDestinationAnchor);
    }
    stackPointer = ZrCore_Function_StackAnchorRestore(state, &anchor);
    returnDestination = hasReturnDestination
                                ? ZrCore_Function_StackAnchorRestore(state, &returnDestinationAnchor)
                                : ZR_NULL;
    if (stackPointer == ZR_NULL) {
        return ZR_NULL;
    }

    ZrCore_Function_CallWithoutYieldToDestination(state, stackPointer, resultCount, returnDestination);
    return ZrCore_Function_StackAnchorRestore(state, &anchor);
}

TZrStackValuePointer ZrCore_Function_CallWithoutYieldKnownValueAndRestore(struct SZrState *state,
                                                                          TZrStackValuePointer stackPointer,
                                                                          const SZrTypeValue *callableValue,
                                                                          TZrSize resultCount) {
    SZrFunctionStackAnchor anchor;

    if (state == ZR_NULL || stackPointer == ZR_NULL) {
        return stackPointer;
    }

    ZrCore_Function_StackAnchorInit(state, stackPointer, &anchor);
    return ZrCore_Function_CallWithoutYieldKnownValueAndRestoreAnchor(state, &anchor, callableValue, resultCount);
}

TZrStackValuePointer
ZrCore_Function_CallWithoutYieldKnownVmValueAndRestoreWithReceiverSource(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        SZrTypeValue *callableValue,
        TZrSize resultCount,
        TZrStackValuePointer receiverSourceFrameBase,
        TZrUInt32 receiverSourceSlot) {
    SZrFunctionStackAnchor stackPointerAnchor;
    SZrFunctionStackAnchor receiverSourceFrameAnchor;
    SZrCallInfo *callInfo;

    if (state == ZR_NULL || stackPointer == ZR_NULL || callableValue == ZR_NULL ||
        receiverSourceFrameBase == ZR_NULL || callableValue->isNative) {
        return stackPointer;
    }

    ZrCore_Function_StackAnchorInit(state, stackPointer, &stackPointerAnchor);
    ZrCore_Function_StackAnchorInit(state, receiverSourceFrameBase, &receiverSourceFrameAnchor);
    state->nestedNativeCalls++;
    state->nestedNativeCallYieldFlag++;
    if (ZR_UNLIKELY(state->nestedNativeCalls >= ZR_VM_MAX_NATIVE_CALL_STACK)) {
        ZrCore_Function_CheckStack(state, 0, stackPointer);
        ZrCore_Function_CheckNativeStack(state);
    }

    stackPointer = ZrCore_Function_StackAnchorRestore(state, &stackPointerAnchor);
    receiverSourceFrameBase = ZrCore_Function_StackAnchorRestore(state, &receiverSourceFrameAnchor);
    callInfo = ZrCore_Function_PreCallKnownVmValueWithReceiverSource(
            state,
            stackPointer,
            callableValue,
            resultCount,
            ZR_NULL,
            receiverSourceFrameBase,
            receiverSourceSlot);
    if (callInfo != ZR_NULL) {
        callInfo->callStatus = ZR_CALL_STATUS_CREATE_FRAME;
        ZrCore_Execute(state, callInfo);
    }

    state->nestedNativeCallYieldFlag--;
    state->nestedNativeCalls--;
    return ZrCore_Function_StackAnchorRestore(state, &stackPointerAnchor);
}

TZrStackValuePointer ZrCore_Function_CallAndRestoreAnchor(struct SZrState *state,
                                                    const SZrFunctionStackAnchor *anchor,
                                                    TZrSize resultCount) {
    TZrStackValuePointer stackPointer;

    if (state == ZR_NULL || anchor == ZR_NULL) {
        return ZR_NULL;
    }

    stackPointer = ZrCore_Function_StackAnchorRestore(state, anchor);
    if (stackPointer == ZR_NULL) {
        return ZR_NULL;
    }

    ZrCore_Function_Call(state, stackPointer, resultCount);
    return ZrCore_Function_StackAnchorRestore(state, anchor);
}

TZrStackValuePointer ZrCore_Function_CallWithoutYieldAndRestoreAnchor(struct SZrState *state,
                                                                const SZrFunctionStackAnchor *anchor,
                                                                TZrSize resultCount) {
    TZrStackValuePointer stackPointer;

    if (state == ZR_NULL || anchor == ZR_NULL) {
        return ZR_NULL;
    }

    stackPointer = ZrCore_Function_StackAnchorRestore(state, anchor);
    if (stackPointer == ZR_NULL) {
        return ZR_NULL;
    }

    ZrCore_Function_CallWithoutYield(state, stackPointer, resultCount);
    return ZrCore_Function_StackAnchorRestore(state, anchor);
}

TZrStackValuePointer ZrCore_Function_CallWithoutYieldKnownValueAndRestoreAnchor(struct SZrState *state,
                                                                                const SZrFunctionStackAnchor *anchor,
                                                                                const SZrTypeValue *callableValue,
                                                                                TZrSize resultCount) {
    TZrStackValuePointer stackPointer;

    if (state == ZR_NULL || anchor == ZR_NULL) {
        return ZR_NULL;
    }

    stackPointer = ZrCore_Function_StackAnchorRestore(state, anchor);
    if (stackPointer == ZR_NULL) {
        return ZR_NULL;
    }

    function_call_internal_known(
            state, stackPointer, callableValue, resultCount, 1, ZR_TRUE, ZR_NULL, ZR_NULL);
    return ZrCore_Function_StackAnchorRestore(state, anchor);
}

TZrStackValuePointer
ZrCore_Function_CallWithoutYieldKnownValueAndRestoreWithInterpreterGenericContext(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        const SZrTypeValue *callableValue,
        TZrSize resultCount,
        const SZrTypeValue *interpreterGenericContext) {
    return ZrCore_Function_CallWithoutYieldKnownValueAndRestoreWithInterpreterGenericContexts(
            state,
            stackPointer,
            callableValue,
            resultCount,
            interpreterGenericContext,
            ZR_NULL);
}

TZrStackValuePointer
ZrCore_Function_CallWithoutYieldKnownValueAndRestoreWithInterpreterGenericContexts(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        const SZrTypeValue *callableValue,
        TZrSize resultCount,
        const SZrTypeValue *interpreterGenericContext,
        const SZrTypeValue *interpreterGenericMethodContext) {
    SZrFunctionStackAnchor anchor;

    if (state == ZR_NULL || stackPointer == ZR_NULL || callableValue == ZR_NULL ||
        callableValue->isNative ||
        (interpreterGenericContext == ZR_NULL &&
         interpreterGenericMethodContext == ZR_NULL) ||
        (interpreterGenericContext != ZR_NULL &&
         (interpreterGenericContext->type != ZR_VALUE_TYPE_OBJECT ||
          interpreterGenericContext->value.object == ZR_NULL)) ||
        (interpreterGenericMethodContext != ZR_NULL &&
         (interpreterGenericMethodContext->type != ZR_VALUE_TYPE_OBJECT ||
          interpreterGenericMethodContext->value.object == ZR_NULL))) {
        return stackPointer;
    }

    ZrCore_Function_StackAnchorInit(state, stackPointer, &anchor);
    stackPointer = ZrCore_Function_StackAnchorRestore(state, &anchor);
    function_call_internal_known(
            state,
            stackPointer,
            callableValue,
            resultCount,
            1u,
            ZR_TRUE,
            interpreterGenericContext,
            interpreterGenericMethodContext);
    return ZrCore_Function_StackAnchorRestore(state, &anchor);
}

static ZR_FORCE_INLINE SZrCallInfo *function_acquire_call_info(struct SZrState *state) {
    SZrCallInfo *callInfo;

    ZR_ASSERT(state != ZR_NULL);

    callInfo = state->callInfoList->next;
    if (ZR_LIKELY(callInfo != ZR_NULL)) {
        return callInfo;
    }

    return ZrCore_CallInfo_Extend(state);
}

static ZR_FORCE_INLINE void function_assign_debug_frame_generation(SZrState *state,
                                                                    SZrCallInfo *callInfo) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(callInfo != ZR_NULL);

    state->debugFrameGenerationNext++;
    if (state->debugFrameGenerationNext == 0u) {
        state->debugFrameGenerationNext++;
    }
    callInfo->debugFrameGeneration = state->debugFrameGenerationNext;
}

static ZR_FORCE_INLINE TZrDebugSignal function_debug_trap_from_hook_signal(TZrUInt32 debugHookSignal) {
    return (TZrDebugSignal)(((debugHookSignal & (ZR_DEBUG_HOOK_MASK_LINE | ZR_DEBUG_HOOK_MASK_COUNT)) != 0)
                                    ? debugHookSignal
                                    : ZR_DEBUG_SIGNAL_NONE);
}

static ZR_FORCE_INLINE void function_init_call_info_common(SZrState *state,
                                                           SZrCallInfo *callInfo,
                                                           SZrCallInfo *previous,
                                                           TZrStackValuePointer basePointer,
                                                           TZrStackValuePointer topPointer,
                                                           TZrSize resultCount) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(callInfo != ZR_NULL);

    callInfo->functionBase.valuePointer = basePointer;
    callInfo->functionTop.valuePointer = topPointer;
    callInfo->previous = previous;
    callInfo->expectedReturnCount = resultCount;
    callInfo->metadataFunction = ZR_NULL;
    function_clear_call_info_frame_storage_slot_count(callInfo);
    function_assign_debug_frame_generation(state, callInfo);
}

static ZR_FORCE_INLINE void function_reinitialize_native_call_info_runtime_state(SZrCallInfo *callInfo,
                                                                                 TZrStackValuePointer returnDestination) {
    ZR_ASSERT(callInfo != ZR_NULL);

    callInfo->callStatus = ZR_CALL_STATUS_NATIVE_CALL;
    callInfo->metadataFunction = ZR_NULL;
    ZrCore_Value_ResetAsNullNoProfile(&callInfo->interpreterGenericContext);
    ZrCore_Value_ResetAsNullNoProfile(&callInfo->interpreterGenericMethodContext);
    callInfo->context = (TZrCallInfoContext) {0};
    callInfo->yieldContext = (TZrCallInfoYieldContext) {0};
    callInfo->returnDestination = returnDestination;
    callInfo->returnDestinationReusableOffset = 0;
    callInfo->hasReturnDestination = returnDestination != ZR_NULL;
    callInfo->argumentSourceFrameBase.valuePointer = ZR_NULL;
    callInfo->argumentSourceFrameBaseReusableOffset = 0;
    callInfo->argumentSourceStartSlot = 0;
    callInfo->hasArgumentSourceFrame = ZR_FALSE;
}

static ZR_FORCE_INLINE void function_reinitialize_vm_call_info_runtime_state(SZrCallInfo *callInfo,
                                                                             EZrCallStatus callStatus,
                                                                             TZrStackValuePointer returnDestination,
                                                                             const TZrInstruction *programCounter,
                                                                             TZrDebugSignal trap) {
    ZR_ASSERT(callInfo != ZR_NULL);

    callInfo->callStatus = callStatus;
    callInfo->metadataFunction = ZR_NULL;
    ZrCore_Value_ResetAsNullNoProfile(&callInfo->interpreterGenericContext);
    ZrCore_Value_ResetAsNullNoProfile(&callInfo->interpreterGenericMethodContext);
    callInfo->context = (TZrCallInfoContext) {0};
    callInfo->context.context.programCounter = programCounter;
    callInfo->context.context.trap = trap;
    callInfo->yieldContext = (TZrCallInfoYieldContext) {0};
    callInfo->returnDestination = returnDestination;
    callInfo->returnDestinationReusableOffset = 0;
    callInfo->hasReturnDestination = returnDestination != ZR_NULL;
    callInfo->argumentSourceFrameBase.valuePointer = ZR_NULL;
    callInfo->argumentSourceFrameBaseReusableOffset = 0;
    callInfo->argumentSourceStartSlot = 0;
    callInfo->hasArgumentSourceFrame = ZR_FALSE;
}

static ZR_FORCE_INLINE void function_init_native_call_info(SZrState *state,
                                                           SZrCallInfo *callInfo,
                                                           SZrCallInfo *previous,
                                                           TZrStackValuePointer basePointer,
                                                           TZrStackValuePointer topPointer,
                                                           TZrSize resultCount,
                                                           TZrStackValuePointer returnDestination) {
    function_init_call_info_common(state,
                                   callInfo,
                                   previous,
                                   basePointer,
                                   topPointer,
                                   resultCount);
    function_reinitialize_native_call_info_runtime_state(callInfo, returnDestination);
}

static ZR_FORCE_INLINE void function_init_vm_call_info(SZrState *state,
                                                       SZrCallInfo *callInfo,
                                                       SZrCallInfo *previous,
                                                       TZrStackValuePointer basePointer,
                                                       TZrStackValuePointer topPointer,
                                                       TZrSize resultCount,
                                                       TZrStackValuePointer returnDestination,
                                                       TZrSize frameStorageSlotCount,
                                                       const TZrInstruction *programCounter,
                                                       TZrDebugSignal trap) {
    function_init_call_info_common(state,
                                   callInfo,
                                   previous,
                                   basePointer,
                                   topPointer,
                                   resultCount);
    function_reinitialize_vm_call_info_runtime_state(callInfo,
                                                     ZR_CALL_STATUS_NONE,
                                                     returnDestination,
                                                     programCounter,
                                                     trap);
    function_set_call_info_frame_storage_slot_count(
            callInfo, frameStorageSlotCount);
}

static ZR_FORCE_INLINE void function_reset_stack_slots_to_null(TZrStackValuePointer start,
                                                               TZrStackValuePointer end) {
    ZR_ASSERT(start != ZR_NULL);
    ZR_ASSERT(end != ZR_NULL);
    ZR_ASSERT(end >= start);

    while (start < end) {
        TZrSize count = (TZrSize)(end - start);

        if (count > ZR_FUNCTION_NULL_STACK_SLOT_COUNT) {
            count = ZR_FUNCTION_NULL_STACK_SLOT_COUNT;
        }
        memcpy(start, CZrFunctionNullStackSlots, count * sizeof(*start));
        start += count;
    }
}

static ZR_FORCE_INLINE void function_restore_call_pointers_after_stack_check(
        struct SZrState *state,
        TZrSize size,
        TZrStackValuePointer checkPointer,
        TZrStackValuePointer *stackPointer,
        TZrStackValuePointer *returnDestination) {
    SZrFunctionStackAnchor stackPointerAnchor;
    SZrFunctionStackAnchor returnDestinationAnchor;
    TZrBool hasReturnDestination;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(checkPointer != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(*stackPointer != ZR_NULL);

    if (ZR_LIKELY(state->stackTail.valuePointer - checkPointer >= (TZrMemoryOffset) size)) {
        return;
    }

    hasReturnDestination = returnDestination != ZR_NULL && *returnDestination != ZR_NULL;
    ZrCore_Function_StackAnchorInit(state, *stackPointer, &stackPointerAnchor);
    if (hasReturnDestination) {
        ZrCore_Function_StackAnchorInit(state, *returnDestination, &returnDestinationAnchor);
    }

    ZrCore_Function_CheckStackAndGc(state, size, checkPointer);
    *stackPointer = ZrCore_Function_StackAnchorRestore(state, &stackPointerAnchor);
    if (hasReturnDestination) {
        *returnDestination = ZrCore_Function_StackAnchorRestore(state, &returnDestinationAnchor);
    }
}

typedef struct SZrFunctionCallInfoStackAnchors {
    SZrFunctionStackAnchor functionBase;
    SZrFunctionStackAnchor functionTop;
    SZrFunctionStackAnchor returnDestination;
    SZrFunctionStackAnchor argumentSourceFrameBase;
    TZrBool hasFunctionBase;
    TZrBool hasFunctionTop;
    TZrBool hasReturnDestination;
    TZrBool hasArgumentSourceFrameBase;
} SZrFunctionCallInfoStackAnchors;

static ZR_FORCE_INLINE void function_call_info_stack_anchors_init(
        struct SZrState *state,
        SZrCallInfo *callInfo,
        SZrFunctionCallInfoStackAnchors *anchors) {
    if (anchors == ZR_NULL) {
        return;
    }

    *anchors = (SZrFunctionCallInfoStackAnchors) {0};
    if (state == ZR_NULL || callInfo == ZR_NULL) {
        return;
    }

    if (callInfo->functionBase.valuePointer != ZR_NULL) {
        ZrCore_Function_StackAnchorInit(state, callInfo->functionBase.valuePointer, &anchors->functionBase);
        anchors->hasFunctionBase = ZR_TRUE;
    }
    if (callInfo->functionTop.valuePointer != ZR_NULL) {
        ZrCore_Function_StackAnchorInit(state, callInfo->functionTop.valuePointer, &anchors->functionTop);
        anchors->hasFunctionTop = ZR_TRUE;
    }
    if (callInfo->hasReturnDestination && callInfo->returnDestination != ZR_NULL) {
        ZrCore_Function_StackAnchorInit(state, callInfo->returnDestination, &anchors->returnDestination);
        anchors->hasReturnDestination = ZR_TRUE;
    }
    if (callInfo->hasArgumentSourceFrame && callInfo->argumentSourceFrameBase.valuePointer != ZR_NULL) {
        ZrCore_Function_StackAnchorInit(state,
                                        callInfo->argumentSourceFrameBase.valuePointer,
                                        &anchors->argumentSourceFrameBase);
        anchors->hasArgumentSourceFrameBase = ZR_TRUE;
    }
}

static ZR_FORCE_INLINE void function_call_info_stack_anchors_restore(
        struct SZrState *state,
        SZrCallInfo *callInfo,
        const SZrFunctionCallInfoStackAnchors *anchors) {
    if (state == ZR_NULL || callInfo == ZR_NULL || anchors == ZR_NULL) {
        return;
    }

    if (anchors->hasFunctionBase) {
        callInfo->functionBase.valuePointer = ZrCore_Function_StackAnchorRestore(state, &anchors->functionBase);
    }
    if (anchors->hasFunctionTop) {
        callInfo->functionTop.valuePointer = ZrCore_Function_StackAnchorRestore(state, &anchors->functionTop);
    }
    if (anchors->hasReturnDestination) {
        callInfo->returnDestination = ZrCore_Function_StackAnchorRestore(state, &anchors->returnDestination);
    }
    if (anchors->hasArgumentSourceFrameBase) {
        callInfo->argumentSourceFrameBase.valuePointer =
                ZrCore_Function_StackAnchorRestore(state, &anchors->argumentSourceFrameBase);
    }
}

static ZR_FORCE_INLINE void function_call_info_stack_anchors_restore_and_reanchor(
        struct SZrState *state,
        SZrCallInfo *callInfo,
        SZrFunctionCallInfoStackAnchors *anchors,
        TZrStackValuePointer *stackPointer) {
    function_call_info_stack_anchors_restore(state, callInfo, anchors);
    if (stackPointer != ZR_NULL && callInfo != ZR_NULL && callInfo->functionBase.valuePointer != ZR_NULL) {
        *stackPointer = callInfo->functionBase.valuePointer;
    }
    function_call_info_stack_anchors_init(state, callInfo, anchors);
}

static ZR_FORCE_INLINE TZrSize function_resolve_vm_entry_clear_stack_size(const SZrFunction *function) {
    TZrSize clearStackSize;
    SZrFunction *mutableFunction;
    TZrBool requiresGcSafeLogicalFrame;

    ZR_ASSERT(function != ZR_NULL);

    requiresGcSafeLogicalFrame = (TZrBool)(function->frameSlotLayouts != ZR_NULL &&
                                           function->frameSlotLayoutLength > 0u &&
                                           function->frameByteSize > 0u);
    if (function->vmEntryClearStackSizePlusOne != 0u &&
        (!requiresGcSafeLogicalFrame ||
         function->vmEntryClearStackSizePlusOne > function->stackSize)) {
        return (TZrSize)(function->vmEntryClearStackSizePlusOne - 1u);
    }

    clearStackSize = requiresGcSafeLogicalFrame ? function->stackSize : function->parameterCount;
    if (!requiresGcSafeLogicalFrame &&
        function->localVariableList != ZR_NULL && function->localVariableLength > 0) {
        for (TZrUInt32 index = 0; index < function->localVariableLength; index++) {
            const SZrFunctionLocalVariable *localVariable = &function->localVariableList[index];
            TZrSize localNextSlot;

            if (localVariable->offsetActivate != 0) {
                continue;
            }

            localNextSlot = (TZrSize)localVariable->stackSlot + 1;
            if (localNextSlot > clearStackSize) {
                clearStackSize = localNextSlot;
            }
        }
    }

    if (clearStackSize > function->stackSize) {
        clearStackSize = function->stackSize;
    }

    mutableFunction = ZR_CAST(SZrFunction *, function);
    ZR_ASSERT(clearStackSize < UINT32_MAX);
    mutableFunction->vmEntryClearStackSizePlusOne = (TZrUInt32)clearStackSize + 1u;
    return clearStackSize;
}

static ZR_FORCE_INLINE void function_initialize_vm_frame_slots(TZrStackValuePointer functionBase,
                                                               TZrSize preservedArgumentCount,
                                                               TZrSize stackSize) {
    ZR_ASSERT(functionBase != ZR_NULL);

    if (preservedArgumentCount > stackSize) {
        preservedArgumentCount = stackSize;
    }

    function_reset_stack_slots_to_null(functionBase + 1 + preservedArgumentCount, functionBase + 1 + stackSize);
}

static ZR_FORCE_INLINE void function_initialize_vm_frame_storage_padding(TZrStackValuePointer functionBase,
                                                                         TZrSize stackSize,
                                                                         TZrSize frameStorageSlotCount) {
    ZR_ASSERT(functionBase != ZR_NULL);

    if (frameStorageSlotCount <= stackSize) {
        return;
    }

    function_reset_stack_slots_to_null(functionBase + 1 + stackSize, functionBase + 1 + frameStorageSlotCount);
}

void ZrCore_Function_InitializeFrameLayoutStorage(struct SZrState *state,
                                                  TZrStackValuePointer functionBase,
                                                  const SZrFunction *function,
                                                  TZrSize preservedArgumentCount) {
    TZrStackValuePointer frameBase;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(functionBase != ZR_NULL);

    if (function == ZR_NULL ||
        function->frameSlotLayouts == ZR_NULL ||
        function->frameSlotLayoutLength == 0u ||
        function->frameByteSize == 0u) {
        return;
    }

    frameBase = functionBase + 1;
    if (ZrCore_Function_HasDirectValueFrameSlotSummary(function)) {
        TZrUInt32 firstInitializeSlot =
                preservedArgumentCount < function->parameterCount
                        ? (TZrUInt32)preservedArgumentCount
                        : (TZrUInt32)function->parameterCount;
        TZrByte *byteValueBase =
                (TZrByte *)frameBase +
                function->stackSize * sizeof(SZrTypeValueOnStack);

        ZrCore_Profile_RecordHelperCurrent(
                ZR_PROFILE_HELPER_FRAME_VALUE_INITIALIZATION_DIRECT);
        for (TZrUInt32 index = firstInitializeSlot;
             index < function->frameSlotLayoutLength;
             index++) {
            SZrTypeValue *directValue =
                    (SZrTypeValue *)(byteValueBase +
                                     index * sizeof(SZrTypeValueOnStack));

            function_initialize_frame_value_slot_no_profile(directValue);
        }
        return;
    }

    ZrCore_Profile_RecordHelperCurrent(
            ZR_PROFILE_HELPER_FRAME_VALUE_INITIALIZATION_CHECKED);
    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        SZrTypeValue *directValue;
        SZrStackFramePlace place;

        if ((slotLayout->reserved0 &
             (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
              ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS |
              ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS)) != 0u ||
            (slotLayout->isParameter &&
             slotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE &&
             function_frame_layout_parameter_index_for_stack_slot(function, slotLayout->stackSlot) <
                     preservedArgumentCount)) {
            continue;
        }

        directValue = ZrCore_Function_TryGetDirectFrameValueSlotLayout(
                function, slotLayout, frameBase);
        if (directValue != ZR_NULL) {
            function_initialize_frame_value_slot_no_profile(directValue);
            continue;
        }

        if (!ZrCore_Function_MakeFrameSlotPlace(
                    state,
                    function,
                    frameBase,
                    slotLayout->stackSlot,
                    &place)) {
            continue;
        }

        if (slotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE &&
            slotLayout->byteSize >= (TZrUInt32)sizeof(SZrTypeValue)) {
            function_initialize_frame_value_slot_no_profile((SZrTypeValue *)place.address);
            continue;
        }

        if (slotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            (void)ZrCore_Function_InitInlineStorage(state,
                                                    function,
                                                    slotLayout->typeLayoutId,
                                                    place.address,
                                                    place.byteSize);
        }
    }
}

static ZR_FORCE_INLINE TZrBool function_stack_slot_intersects_value_frame_slot(
        struct SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrStackValuePointer stackSlot) {
    SZrTypeValue *stackValue;

    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL || stackSlot == ZR_NULL ||
        function->frameSlotLayouts == ZR_NULL) {
        return ZR_FALSE;
    }

    stackValue = ZrCore_Stack_GetValue(stackSlot);
    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        const SZrTypeValue *frameValue;
        SZrTypeValue *directValue;
        SZrStackFramePlace place;

        if (slotLayout->slotKind !=
                    (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            slotLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue)) {
            continue;
        }

        directValue = ZrCore_Function_TryGetDirectFrameValueSlotLayout(
                function, slotLayout, frameBase);
        if (directValue != ZR_NULL) {
            frameValue = directValue;
        } else {
            if (!ZrCore_Function_MakeFrameSlotPlace(
                        state,
                        function,
                        frameBase,
                        slotLayout->stackSlot,
                        &place)) {
                continue;
            }
            frameValue = (const SZrTypeValue *)place.address;
        }

        if (ZrCore_Value_SlotsOverlapNoProfile(frameValue, stackValue)) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

#define FUNCTION_REUSE_SLOT_WORD_BITS 64u
#define FUNCTION_REUSE_SLOT_WORDS 8u

static ZR_FORCE_INLINE void function_mark_reused_slots(TZrUInt64 *typedSlots,
                                                       TZrSize slotCount,
                                                       TZrUInt64 start,
                                                       TZrUInt64 end,
                                                       TZrSize slotExtent) {
    for (TZrUInt64 slot = start / sizeof(SZrTypeValueOnStack);
         slot < slotCount && slot * sizeof(SZrTypeValueOnStack) < end;
         slot++) {
        if (start < slot * sizeof(SZrTypeValueOnStack) + slotExtent) {
            typedSlots[slot / FUNCTION_REUSE_SLOT_WORD_BITS] |=
                    (TZrUInt64)1u << (slot % FUNCTION_REUSE_SLOT_WORD_BITS);
        }
    }
}

/* Mark every dense slot whose bytes belong to typed frame storage, in one walk
 * over the layouts. Answers exactly what the two per-slot queries answer.
 * Returns false when the caller has to ask them instead: a value alias resolves
 * through a binding held in the frame that is being cleared. */
static ZR_FORCE_INLINE TZrBool function_try_mark_typed_frame_slots(struct SZrState *state,
                                                                   const SZrFunction *function,
                                                                   TZrStackValuePointer frameBase,
                                                                   TZrSize slotCount,
                                                                   TZrUInt64 *typedSlots) {
    if (slotCount > FUNCTION_REUSE_SLOT_WORDS * FUNCTION_REUSE_SLOT_WORD_BITS) {
        return ZR_FALSE;
    }
    if (function == ZR_NULL || function->frameSlotLayouts == ZR_NULL) {
        return ZR_TRUE;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        TZrUInt64 start = slotLayout->byteOffset;

        if (slotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            function_mark_reused_slots(typedSlots, slotCount, start, start + slotLayout->byteSize,
                                       sizeof(SZrTypeValueOnStack));
            continue;
        }
        if (slotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            slotLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue)) {
            continue;
        }
        if ((slotLayout->reserved0 & (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
                                      ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS |
                                      ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS)) != 0u) {
            return ZR_FALSE;
        }
        if (!ZrCore_Function_IsDirectFrameValueSlotLayout(function, slotLayout)) {
            SZrStackFramePlace place;

            if (!ZrCore_Function_MakeFrameSlotPlace(
                        state, function, frameBase, slotLayout->stackSlot, &place)) {
                continue;
            }
            start = (TZrUInt64)((const TZrByte *)place.address - (const TZrByte *)frameBase);
        }
        function_mark_reused_slots(typedSlots, slotCount, start, start + sizeof(SZrTypeValue),
                                   sizeof(SZrTypeValue));
    }
    return ZR_TRUE;
}

static ZR_FORCE_INLINE void function_reuse_vm_frame_slots(struct SZrState *state,
                                                          TZrStackValuePointer functionBase,
                                                          const SZrFunction *previousFunction,
                                                          TZrSize preservedArgumentCount,
                                                          TZrSize previousStackSize,
                                                          TZrSize nextStackSize) {
    TZrSize slotIndex;
    TZrUInt64 typedSlots[FUNCTION_REUSE_SLOT_WORDS] = {0};
    TZrBool hasTypedSlots;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(functionBase != ZR_NULL);

    if (preservedArgumentCount > previousStackSize) {
        preservedArgumentCount = previousStackSize;
    }
    hasTypedSlots = function_try_mark_typed_frame_slots(
            state, previousFunction, functionBase + 1, previousStackSize, typedSlots);

    for (slotIndex = preservedArgumentCount; slotIndex < previousStackSize; slotIndex++) {
        TZrStackValuePointer stackSlot = functionBase + 1 + slotIndex;
        TZrBool isTyped =
                hasTypedSlots
                        ? (TZrBool)((typedSlots[slotIndex / FUNCTION_REUSE_SLOT_WORD_BITS] >>
                                     (slotIndex % FUNCTION_REUSE_SLOT_WORD_BITS)) & 1u)
                        : (TZrBool)(ZrCore_Function_FrameStackSlotIntersectsInlineStruct(
                                            previousFunction, functionBase + 1, stackSlot) ||
                                    function_stack_slot_intersects_value_frame_slot(
                                            state, previousFunction, functionBase + 1, stackSlot));

        if (isTyped) {
            *stackSlot = CZrFunctionNullStackSlots[0];
            continue;
        }

        ZrCore_Ownership_ReleaseValue(state, ZrCore_Stack_GetValue(stackSlot));
    }

    if (nextStackSize <= previousStackSize) {
        return;
    }

    function_reset_stack_slots_to_null(functionBase + 1 + previousStackSize, functionBase + 1 + nextStackSize);
}

static ZR_FORCE_INLINE TZrStackValuePointer function_inline_frame_base_from_call_info(const SZrCallInfo *callInfo) {
    if (callInfo == ZR_NULL || callInfo->functionBase.valuePointer == ZR_NULL) {
        return ZR_NULL;
    }

    return callInfo->functionBase.valuePointer + 1;
}

void ZrCore_Function_SetCallInfoArgumentSourceFrame(struct SZrCallInfo *callInfo,
                                                    TZrStackValuePointer sourceFrameBase,
                                                    TZrUInt32 sourceStartSlot) {
    if (callInfo == ZR_NULL) {
        return;
    }

    callInfo->argumentSourceFrameBase.valuePointer = sourceFrameBase;
    callInfo->argumentSourceFrameBaseReusableOffset = 0;
    callInfo->argumentSourceStartSlot = sourceStartSlot;
    callInfo->hasArgumentSourceFrame = sourceFrameBase != ZR_NULL;
}

TZrStackValuePointer ZrCore_Function_GetCallInfoFrameStorageTop(struct SZrState *state,
                                                                const struct SZrCallInfo *callInfo) {
    SZrFunction *function;
    TZrStackValuePointer frameBase;
    TZrUInt32 frameStorageSlotCountPlusOne;

    if (state == ZR_NULL || callInfo == ZR_NULL) {
        return ZR_NULL;
    }

    /* Native/AOT entries reserve a dense window, which may exceed their VM
     * metadata's storage. A child must start beyond that whole live window. */
    if (!ZR_CALL_INFO_IS_VM(callInfo)) {
        return callInfo->functionTop.valuePointer;
    }

    frameBase = function_inline_frame_base_from_call_info(callInfo);
    if (frameBase == ZR_NULL) {
        return ZR_NULL;
    }
    frameStorageSlotCountPlusOne =
            ZrCore_CallInfo_GetFrameStorageSlotCountPlusOne(callInfo);
    if (frameStorageSlotCountPlusOne != 0u) {
        return frameBase + frameStorageSlotCountPlusOne - 1u;
    }

    function = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, (SZrCallInfo *)callInfo);
    if (function == ZR_NULL) {
        return ZR_NULL;
    }

    return frameBase + ZrCore_Function_GetFrameStorageSlotCount(function);
}

static ZR_FORCE_INLINE TZrBool function_stack_slot_from_frame_pointer(TZrStackValuePointer frameBase,
                                                                      TZrStackValuePointer stackPointer,
                                                                      TZrUInt32 *outStackSlot) {
    TZrMemoryOffset stackSlot;

    if (frameBase == ZR_NULL || stackPointer == ZR_NULL || outStackSlot == ZR_NULL ||
        stackPointer < frameBase) {
        return ZR_FALSE;
    }

    stackSlot = stackPointer - frameBase;
    if (stackSlot < 0 || stackSlot > UINT32_MAX) {
        return ZR_FALSE;
    }

    *outStackSlot = (TZrUInt32)stackSlot;
    return ZR_TRUE;
}

static TZrBool function_frame_layout_slot_from_frame_pointer(SZrState *state,
                                                             const SZrFunction *function,
                                                             TZrStackValuePointer frameBase,
                                                             TZrStackValuePointer stackPointer,
                                                             TZrUInt32 *outStackSlot) {
    const TZrByte *stackBaseAddress;
    const TZrByte *stackTailAddress;
    const TZrByte *stackAddress;
    TZrUInt32 logicalStackSlot;

    if (state == ZR_NULL ||
        function == ZR_NULL ||
        frameBase == ZR_NULL ||
        stackPointer == ZR_NULL ||
        outStackSlot == ZR_NULL ||
        function->frameSlotLayouts == ZR_NULL ||
        function->frameSlotLayoutLength == 0u ||
        state->stackBase.valuePointer == ZR_NULL ||
        state->stackTail.valuePointer == ZR_NULL ||
        state->stackTail.valuePointer < state->stackBase.valuePointer) {
        return ZR_FALSE;
    }

    stackBaseAddress = (const TZrByte *)state->stackBase.valuePointer;
    stackTailAddress = (const TZrByte *)state->stackTail.valuePointer;
    stackAddress = (const TZrByte *)stackPointer;
    if (function_stack_slot_from_frame_pointer(
                frameBase, stackPointer, &logicalStackSlot) &&
        ZrCore_Function_IsDirectFrameValueSlot(function, logicalStackSlot)) {
        *outStackSlot = logicalStackSlot;
        return ZR_TRUE;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        SZrTypeValue *directValue;
        SZrStackFramePlace place;
        const TZrByte *placeStart;
        const TZrByte *placeEnd;

        /* Most slots lie elsewhere. Only an alias is stored somewhere other than at its offset. */
        if (slotLayout->stackSlot == index &&
            (slotLayout->reserved0 & (ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS |
                                      ZR_FUNCTION_FRAME_SLOT_FLAG_INDIRECT_ALIAS)) == 0u) {
            TZrMemoryOffset distance = stackAddress - (const TZrByte *)frameBase - (TZrMemoryOffset)slotLayout->byteOffset;

            if (distance < 0 || distance >= (TZrMemoryOffset)slotLayout->byteSize) {
                continue;
            }
        }
        directValue = ZrCore_Function_TryGetDirectFrameValueSlotLayout(
                function, slotLayout, frameBase);
        if (directValue != ZR_NULL) {
            placeStart = (const TZrByte *)directValue;
            if (placeStart < stackBaseAddress ||
                placeStart > stackTailAddress ||
                (TZrMemoryOffset)slotLayout->byteSize >
                        stackTailAddress - placeStart) {
                continue;
            }
            placeEnd = placeStart + slotLayout->byteSize;
        } else {
            if (!ZrCore_Function_MakeFrameSlotPlace(
                        state,
                        function,
                        frameBase,
                        slotLayout->stackSlot,
                        &place)) {
                continue;
            }
            placeStart = (const TZrByte *)place.address;
            placeEnd = placeStart + place.byteSize;
        }

        if (stackAddress >= placeStart && stackAddress < placeEnd) {
            *outStackSlot = slotLayout->stackSlot;
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

const SZrTypeValue *function_get_frame_return_source_value(
        SZrState *state,
        const SZrCallInfo *callInfo,
        TZrStackValuePointer returnSource,
        TZrStackValuePointer returnDestination,
        SZrTypeValue *materializedValue) {
    SZrFunction *calleeFunction;
    TZrStackValuePointer calleeFrameBase;
    TZrUInt32 sourceStackSlot;
    const SZrFunctionFrameSlotLayout *sourceSlotLayout;
    SZrStackFramePlace sourcePlace;

    if (state == ZR_NULL || callInfo == ZR_NULL || returnSource == ZR_NULL) {
        return ZR_NULL;
    }

    /* Native/AOT entry frames use dense stack values. Merely carrying a VM
     * metadata function does not activate its byte-frame VALUE mirrors. */
    if (!ZR_CALL_INFO_IS_VM(callInfo)) return ZrCore_Stack_GetValue(returnSource);

    calleeFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, (SZrCallInfo *)callInfo);
    calleeFrameBase = function_inline_frame_base_from_call_info(callInfo);
    if (calleeFunction == ZR_NULL || calleeFrameBase == ZR_NULL) {
        return ZrCore_Stack_GetValue(returnSource);
    }

    if (!function_frame_layout_slot_from_frame_pointer(state,
                                                       calleeFunction,
                                                       calleeFrameBase,
                                                       returnSource,
                                                       &sourceStackSlot) &&
        !function_stack_slot_from_frame_pointer(calleeFrameBase, returnSource, &sourceStackSlot)) {
        return ZrCore_Stack_GetValue(returnSource);
    }

    sourceSlotLayout = ZrCore_Function_FindFrameSlotLayout(calleeFunction, sourceStackSlot);
    if (sourceSlotLayout != ZR_NULL &&
        sourceSlotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
        /* Inline destinations use payload copies, even when the layouts did
         * not match. Never turn that path into an allocating boxed return. */
        if (callInfo->previous != ZR_NULL && ZR_CALL_INFO_IS_VM(callInfo->previous) &&
            returnDestination != ZR_NULL) {
            SZrFunction *callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo->previous);
            TZrStackValuePointer callerFrameBase = function_inline_frame_base_from_call_info(callInfo->previous);
            TZrUInt32 destinationStackSlot;
            if (callerFunction != ZR_NULL && callerFrameBase != ZR_NULL &&
                (function_frame_layout_slot_from_frame_pointer(state, callerFunction, callerFrameBase,
                                                                returnDestination, &destinationStackSlot) ||
                 function_stack_slot_from_frame_pointer(callerFrameBase, returnDestination, &destinationStackSlot))) {
                const SZrFunctionFrameSlotLayout *destinationLayout =
                        ZrCore_Function_FindFrameSlotLayout(callerFunction, destinationStackSlot);
                if (destinationLayout != ZR_NULL &&
                    destinationLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
                    return ZrCore_Stack_GetValue(returnSource);
                }
            }
        }
        if (materializedValue == ZR_NULL ||
            !ZrCore_Function_CopyFrameSlotInlineToObjectValue(
                    state, calleeFunction, calleeFrameBase, sourceStackSlot, materializedValue)) {
            ZrCore_Debug_RunError(state, "RETURN: failed to materialize inline value");
            return ZR_NULL;
        }
        if (!ZrCore_Gc_TemporaryRootPush(state, materializedValue->value.object)) {
            ZrCore_Debug_RunError(state, "RETURN: failed to root inline value");
            return ZR_NULL;
        }
        return materializedValue;
    }
    if (sourceSlotLayout != ZR_NULL &&
        sourceSlotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE &&
        sourceSlotLayout->byteSize >= (TZrUInt32)sizeof(SZrTypeValue) &&
        ZrCore_Function_MakeFrameSlotPlace(state,
                                           calleeFunction,
                                           calleeFrameBase,
                                           sourceStackSlot,
                                           &sourcePlace)) {
        return (const SZrTypeValue *)sourcePlace.address;
    }

    return ZrCore_Stack_GetValue(returnSource);
}

static ZR_FORCE_INLINE SZrTypeValue *function_get_frame_return_destination_value(
        SZrState *state,
        const SZrCallInfo *callInfo,
        TZrStackValuePointer returnDestination) {
    SZrFunction *callerFunction;
    TZrStackValuePointer callerFrameBase;
    TZrUInt32 destinationStackSlot;
    const SZrFunctionFrameSlotLayout *destinationSlotLayout;
    SZrStackFramePlace destinationPlace;

    if (state == ZR_NULL || callInfo == ZR_NULL || callInfo->previous == ZR_NULL ||
        returnDestination == ZR_NULL) {
        return returnDestination != ZR_NULL ? ZrCore_Stack_GetValue(returnDestination) : ZR_NULL;
    }

    if (!ZR_CALL_INFO_IS_VM(callInfo->previous)) return ZrCore_Stack_GetValue(returnDestination);

    callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo->previous);
    callerFrameBase = function_inline_frame_base_from_call_info(callInfo->previous);
    if (callerFunction == ZR_NULL || callerFrameBase == ZR_NULL ||
        !function_stack_slot_from_frame_pointer(callerFrameBase, returnDestination, &destinationStackSlot)) {
        return ZrCore_Stack_GetValue(returnDestination);
    }

    destinationSlotLayout = ZrCore_Function_FindFrameSlotLayout(callerFunction, destinationStackSlot);
    if (destinationSlotLayout != ZR_NULL &&
        destinationSlotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE &&
        destinationSlotLayout->byteSize >= (TZrUInt32)sizeof(SZrTypeValue) &&
        ZrCore_Function_MakeFrameSlotPlace(state,
                                           callerFunction,
                                           callerFrameBase,
                                           destinationStackSlot,
                                           &destinationPlace)) {
        return (SZrTypeValue *)destinationPlace.address;
    }

    return ZrCore_Stack_GetValue(returnDestination);
}

static TZrBool function_type_layouts_are_return_copy_compatible(SZrState *state,
                                                                const SZrFunction *sourceFunction,
                                                                const SZrTypeLayout *source,
                                                                const SZrFunction *destinationFunction,
                                                                const SZrTypeLayout *destination);

static ZR_FORCE_INLINE TZrBool function_type_layout_fields_are_compatible(SZrState *state,
                                                                          const SZrFunction *leftFunction,
                                                                          const SZrTypeLayout *left,
                                                                          const SZrFunction *rightFunction,
                                                                          const SZrTypeLayout *right) {
    if (left->fieldCount != right->fieldCount) {
        return ZR_FALSE;
    }
    if (left->fieldCount > 0u && (left->fields == ZR_NULL || right->fields == ZR_NULL)) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0u; index < left->fieldCount; index++) {
        const SZrTypeLayoutField *leftField = &left->fields[index];
        const SZrTypeLayoutField *rightField = &right->fields[index];

        if (leftField->byteOffset != rightField->byteOffset ||
            leftField->byteSize != rightField->byteSize ||
            leftField->flags != rightField->flags) {
            return ZR_FALSE;
        }
        if (leftField->typeLayoutIndex == rightField->typeLayoutIndex) {
            continue;
        }
        /* Each module numbers its own layouts, so the same nested struct can have two numbers. */
        if ((leftField->flags & ZR_TYPE_LAYOUT_FIELD_FLAG_NESTED_LAYOUT) == 0u ||
            !function_type_layouts_are_return_copy_compatible(
                    state,
                    leftFunction,
                    ZrCore_Function_ResolvePrototypeFrameTypeLayout(leftFunction, leftField->typeLayoutIndex, state),
                    rightFunction,
                    ZrCore_Function_ResolvePrototypeFrameTypeLayout(rightFunction, rightField->typeLayoutIndex, state))) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

static TZrBool function_type_layouts_are_return_copy_compatible(SZrState *state,
                                                                const SZrFunction *sourceFunction,
                                                                const SZrTypeLayout *source,
                                                                const SZrFunction *destinationFunction,
                                                                const SZrTypeLayout *destination) {
    if (source == ZR_NULL || destination == ZR_NULL) {
        return ZR_FALSE;
    }

    return (TZrBool)(source->byteSize == destination->byteSize &&
                     source->byteAlign == destination->byteAlign &&
                     source->kind == destination->kind &&
                     source->copyKind == destination->copyKind &&
                     source->dropKind == destination->dropKind &&
                     source->gcFieldCount == destination->gcFieldCount &&
                     source->ownershipFieldCount == destination->ownershipFieldCount &&
                     function_type_layout_fields_are_compatible(
                             state, sourceFunction, source, destinationFunction, destination));
}

TZrBool ZrCore_Function_TryCopyInlineFrameReturnValue(struct SZrState *state,
                                                      const struct SZrCallInfo *callInfo,
                                                      TZrStackValuePointer returnSource,
                                                      TZrStackValuePointer returnDestination,
                                                      FZrFunctionFrameTypeLayoutResolver resolver,
                                                      TZrPtr resolverUserData) {
    SZrFunction *calleeFunction;
    SZrFunction *callerFunction;
    TZrStackValuePointer calleeFrameBase;
    TZrStackValuePointer callerFrameBase;
    TZrUInt32 sourceStackSlot;
    TZrUInt32 destinationStackSlot;
    const SZrFunctionFrameSlotLayout *sourceSlotLayout;
    const SZrFunctionFrameSlotLayout *destinationSlotLayout;
    const SZrTypeLayout *sourceTypeLayout;
    const SZrTypeLayout *destinationTypeLayout;

    if (state == ZR_NULL || callInfo == ZR_NULL || callInfo->previous == ZR_NULL ||
        returnSource == ZR_NULL || returnDestination == ZR_NULL || resolver == ZR_NULL) {
        return ZR_FALSE;
    }

    calleeFrameBase = function_inline_frame_base_from_call_info(callInfo);
    callerFrameBase = function_inline_frame_base_from_call_info(callInfo->previous);
    if (calleeFrameBase == ZR_NULL || callerFrameBase == ZR_NULL ||
        returnSource < calleeFrameBase ||
        returnDestination < callerFrameBase ||
        (callInfo->functionTop.valuePointer != ZR_NULL &&
         returnSource >= callInfo->functionTop.valuePointer) ||
        (callInfo->previous->functionTop.valuePointer != ZR_NULL &&
         returnDestination >= callInfo->previous->functionTop.valuePointer)) {
        return ZR_FALSE;
    }

    calleeFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, (SZrCallInfo *)callInfo);
    callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo->previous);
    if (calleeFunction == ZR_NULL || callerFunction == ZR_NULL) {
        return ZR_FALSE;
    }
    if (ZrCore_Function_HasDirectValueFrameSlotSummary(calleeFunction)) {
        return ZR_FALSE;
    }

    if (!function_frame_layout_slot_from_frame_pointer(state,
                                                       calleeFunction,
                                                       calleeFrameBase,
                                                       returnSource,
                                                       &sourceStackSlot) &&
        !function_stack_slot_from_frame_pointer(calleeFrameBase, returnSource, &sourceStackSlot)) {
        return ZR_FALSE;
    }
    if (!function_frame_layout_slot_from_frame_pointer(state,
                                                       callerFunction,
                                                       callerFrameBase,
                                                       returnDestination,
                                                       &destinationStackSlot) &&
        !function_stack_slot_from_frame_pointer(callerFrameBase, returnDestination, &destinationStackSlot)) {
        return ZR_FALSE;
    }

    sourceSlotLayout = ZrCore_Function_FindFrameSlotLayout(calleeFunction, sourceStackSlot);
    destinationSlotLayout = ZrCore_Function_FindFrameSlotLayout(callerFunction, destinationStackSlot);
    if (sourceSlotLayout == ZR_NULL || destinationSlotLayout == ZR_NULL ||
        sourceSlotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
        destinationSlotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
        return ZR_FALSE;
    }

    sourceTypeLayout = resolver(calleeFunction, sourceSlotLayout->typeLayoutId, resolverUserData);
    destinationTypeLayout = resolver(callerFunction, destinationSlotLayout->typeLayoutId, resolverUserData);
    if (!function_type_layouts_are_return_copy_compatible(
                state, calleeFunction, sourceTypeLayout, callerFunction, destinationTypeLayout)) {
        return ZR_FALSE;
    }

    /* Generated code returns the address of the struct itself. Its bytes are fields, not a value. */
    if (returnSource == calleeFrameBase + sourceStackSlot) {
        (void)ZrCore_Function_CopyObjectValueToFrameSlotInline(state,
                                                               calleeFunction,
                                                               calleeFrameBase,
                                                               sourceStackSlot,
                                                               ZrCore_Stack_GetValue(returnSource));
    }

    /* The nested layouts are looked up in the module of the destination, so its layout has to be used. */
    if (!ZrCore_Function_CopyFrameSlotInline(state,
                                             destinationTypeLayout,
                                             callerFunction,
                                             callerFrameBase,
                                             destinationStackSlot,
                                             calleeFunction,
                                             calleeFrameBase,
                                             sourceStackSlot)) {
        return ZR_FALSE;
    }
    /* The called function can still be in the dense slot. A later copy would take it for the value of the slot. */
    {
        SZrTypeValue *calledValue = ZrCore_Stack_GetValue(callerFrameBase + destinationStackSlot);

        if (calledValue->type == ZR_VALUE_TYPE_FUNCTION || calledValue->type == ZR_VALUE_TYPE_CLOSURE) {
            ZrCore_Value_ResetAsNull(calledValue);
        }
    }
    return ZR_TRUE;
}

TZrBool ZrCore_Function_TryCopyObjectReturnValueToInlineDestination(struct SZrState *state,
                                                                    const struct SZrCallInfo *callInfo,
                                                                    TZrStackValuePointer returnDestination,
                                                                    const struct SZrTypeValue *returnValue) {
    SZrFunction *callerFunction;
    TZrStackValuePointer callerFrameBase;
    TZrUInt32 destinationStackSlot;
    const SZrFunctionFrameSlotLayout *destinationSlotLayout;

    if (state == ZR_NULL || callInfo == ZR_NULL || callInfo->previous == ZR_NULL ||
        returnDestination == ZR_NULL || returnValue == ZR_NULL) {
        return ZR_FALSE;
    }

    callerFrameBase = function_inline_frame_base_from_call_info(callInfo->previous);
    if (callerFrameBase == ZR_NULL ||
        returnDestination < callerFrameBase ||
        (callInfo->previous->functionTop.valuePointer != ZR_NULL &&
         returnDestination >= callInfo->previous->functionTop.valuePointer)) {
        return ZR_FALSE;
    }

    callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo->previous);
    /* A frame that holds only value slots has no inline destination. */
    if (callerFunction == ZR_NULL || ZrCore_Function_HasDirectValueFrameSlotSummary(callerFunction) ||
        (!function_frame_layout_slot_from_frame_pointer(state,
                                                        callerFunction,
                                                        callerFrameBase,
                                                        returnDestination,
                                                        &destinationStackSlot) &&
         !function_stack_slot_from_frame_pointer(callerFrameBase, returnDestination, &destinationStackSlot))) {
        return ZR_FALSE;
    }

    destinationSlotLayout = ZrCore_Function_FindFrameSlotLayout(callerFunction, destinationStackSlot);
    if (destinationSlotLayout == ZR_NULL ||
        destinationSlotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
        return ZR_FALSE;
    }

    return ZrCore_Function_CopyObjectValueToFrameSlotInline(state,
                                                            callerFunction,
                                                            callerFrameBase,
                                                            destinationStackSlot,
                                                            returnValue);
}

static TZrBool function_copy_inline_frame_parameters_from_untyped_call_window(
        SZrState *state,
        const SZrFunction *calleeFunction,
        TZrStackValuePointer calleeFrameBase,
        TZrStackValuePointer callStackPointer) {
    if (state == ZR_NULL || calleeFunction == ZR_NULL ||
        calleeFrameBase == ZR_NULL || callStackPointer == ZR_NULL) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0u; index < calleeFunction->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *parameterLayout = &calleeFunction->frameSlotLayouts[index];
        TZrUInt32 parameterIndex;

        if (!parameterLayout->isParameter ||
            parameterLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            continue;
        }
        if ((parameterLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS) != 0u) {
            return ZR_FALSE;
        }
        if ((parameterLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS) != 0u) {
            continue;
        }

        parameterIndex = function_frame_layout_parameter_index_for_stack_slot(
                calleeFunction, parameterLayout->stackSlot);
        if (!ZrCore_Function_CopyObjectValueToFrameSlotInline(
                    state,
                    calleeFunction,
                    calleeFrameBase,
                    parameterLayout->stackSlot,
                    ZrCore_Stack_GetValue(callStackPointer + 1 + parameterIndex))) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

TZrBool ZrCore_Function_BindAndCopyInlineFrameParametersFromCaller(
        SZrState *state,
        const SZrFunction *calleeFunction,
        TZrStackValuePointer calleeFunctionBase,
        TZrStackValuePointer callStackPointer,
        SZrCallInfo *callInfo) {
    SZrFunction *callerFunction;
    SZrCallInfo *previousCallInfo;
    TZrStackValuePointer calleeFrameBase;
    TZrStackValuePointer callerFrameBase;
    TZrStackValuePointer callerArgumentStart;
    TZrMemoryOffset callerArgumentStartSlot;

    if (!function_precall_has_inline_frame_parameters(calleeFunction)) {
        return ZR_TRUE;
    }
    if (state == ZR_NULL || calleeFunction == ZR_NULL ||
        calleeFunctionBase == ZR_NULL || callStackPointer == ZR_NULL ||
        callInfo == ZR_NULL || callInfo->previous == ZR_NULL) {
        return ZR_FALSE;
    }

    previousCallInfo = callInfo->previous;
    callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, previousCallInfo);
    calleeFrameBase = calleeFunctionBase + 1;
    if (callInfo->hasArgumentSourceFrame) {
        callerFrameBase = callInfo->argumentSourceFrameBase.valuePointer;
        callerArgumentStartSlot = callInfo->argumentSourceStartSlot;
    } else {
        callerFrameBase = function_inline_frame_base_from_call_info(previousCallInfo);
        callerArgumentStart = callStackPointer + 1;
        if (callerArgumentStart < callerFrameBase ||
            (previousCallInfo->functionTop.valuePointer != ZR_NULL &&
             callerArgumentStart > previousCallInfo->functionTop.valuePointer)) {
            return function_copy_inline_frame_parameters_from_untyped_call_window(
                    state, calleeFunction, calleeFrameBase, callStackPointer);
        }

        callerArgumentStartSlot = callerArgumentStart - callerFrameBase;
    }
    if (callerFrameBase == ZR_NULL) {
        return ZR_FALSE;
    }
    if (callerFunction == ZR_NULL) {
        return function_copy_inline_frame_parameters_from_untyped_call_window(
                state, calleeFunction, calleeFrameBase, callStackPointer);
    }

    if (callerArgumentStartSlot < 0 || callerArgumentStartSlot > UINT32_MAX) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0u;
         index < calleeFunction->frameSlotLayoutLength;
         index++) {
        const SZrFunctionFrameSlotLayout *parameterLayout =
                &calleeFunction->frameSlotLayouts[index];
        TZrUInt32 sourceArgumentIndex;
        TZrUInt32 sourceStackSlot;

        if (!parameterLayout->isParameter ||
            (parameterLayout->reserved0 &
             ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS) == 0u) {
            continue;
        }
        sourceArgumentIndex =
                function_frame_layout_parameter_index_for_stack_slot(
                        calleeFunction, parameterLayout->stackSlot);
        if ((TZrUInt32)callerArgumentStartSlot >
            UINT32_MAX - sourceArgumentIndex) {
            return ZR_FALSE;
        }
        sourceStackSlot =
                (TZrUInt32)callerArgumentStartSlot + sourceArgumentIndex;
        if (!ZrCore_Function_BindFrameSlotBorrowedAlias(
                    state,
                    calleeFunction,
                    calleeFrameBase,
                    parameterLayout->stackSlot,
                    previousCallInfo,
                    callerFrameBase,
                    sourceStackSlot)) {
            return ZR_FALSE;
        }
    }

    return ZrCore_Function_CopyInlineFrameParameters(
            state,
            calleeFunction,
            calleeFrameBase,
            callerFunction,
            callerFrameBase,
            (TZrUInt32)callerArgumentStartSlot,
            ZrCore_Function_ResolvePrototypeFrameTypeLayout,
            state);
}

static TZrBool function_bind_inline_frame_parameters_with_receiver_source(
        SZrState *state,
        const SZrFunction *calleeFunction,
        TZrStackValuePointer calleeFunctionBase,
        TZrStackValuePointer callStackPointer,
        SZrCallInfo *callInfo,
        TZrStackValuePointer receiverSourceFrameBase,
        TZrUInt32 receiverSourceSlot) {
    TZrStackValuePointer calleeFrameBase;

    if (!function_precall_has_inline_frame_parameters(calleeFunction)) {
        return ZR_TRUE;
    }
    if (state == ZR_NULL || calleeFunction == ZR_NULL ||
        calleeFunctionBase == ZR_NULL || callStackPointer == ZR_NULL ||
        callInfo == ZR_NULL || callInfo->previous == ZR_NULL ||
        receiverSourceFrameBase == ZR_NULL) {
        return ZR_FALSE;
    }

    calleeFrameBase = calleeFunctionBase + 1;
    for (TZrUInt32 index = 0u; index < calleeFunction->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *parameterLayout =
                &calleeFunction->frameSlotLayouts[index];
        TZrUInt32 parameterIndex;

        if (!parameterLayout->isParameter ||
            parameterLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            continue;
        }

        parameterIndex = function_frame_layout_parameter_index_for_stack_slot(
                calleeFunction, parameterLayout->stackSlot);
        if ((parameterLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS) != 0u) {
            if (parameterIndex != 0u ||
                !ZrCore_Function_BindFrameSlotBorrowedAlias(
                        state,
                        calleeFunction,
                        calleeFrameBase,
                        parameterLayout->stackSlot,
                        callInfo->previous,
                        receiverSourceFrameBase,
                        receiverSourceSlot)) {
                return ZR_FALSE;
            }
            continue;
        }
        if ((parameterLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS) != 0u) {
            continue;
        }

        if (!ZrCore_Function_CopyObjectValueToFrameSlotInline(
                    state,
                    calleeFunction,
                    calleeFrameBase,
                    parameterLayout->stackSlot,
                    ZrCore_Stack_GetValue(callStackPointer + 1 + parameterIndex))) {
            return ZR_FALSE;
        }
    }

    return ZR_TRUE;
}

static TZrBool function_prepare_inline_frame_parameters(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer functionBase,
        SZrCallInfo *callInfo,
        TZrBool hasReceiverSourceFrame,
        TZrStackValuePointer receiverSourceFrameBase,
        TZrUInt32 receiverSourceSlot) {
    if (!function_precall_has_inline_frame_parameters(function)) {
        return ZR_TRUE;
    }
    if (!(hasReceiverSourceFrame
                  ? function_bind_inline_frame_parameters_with_receiver_source(state,
                                                                               function,
                                                                               functionBase,
                                                                               functionBase,
                                                                               callInfo,
                                                                               receiverSourceFrameBase,
                                                                               receiverSourceSlot)
                  : ZrCore_Function_BindAndCopyInlineFrameParametersFromCaller(
                            state, function, functionBase, functionBase, callInfo))) {
        return ZR_FALSE;
    }

    /* The frame has its own copy of each struct now. An argument object left in the dense slot would keep the old
     * values once the function changes its parameter. */
    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *layout = &function->frameSlotLayouts[index];
        SZrTypeValue *argument;

        if (!layout->isParameter || (layout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS) != 0u ||
            layout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            continue;
        }
        argument = ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer + 1 + layout->stackSlot);
        if (argument->type == ZR_VALUE_TYPE_OBJECT && argument->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE) {
            ZrCore_Value_ResetAsNullNoProfile(argument);
        }
    }
    return ZR_TRUE;
}

static ZR_FORCE_INLINE void function_release_value_frame_argument_source_owners(
        SZrState *state,
        const SZrFunction *calleeFunction,
        const SZrFunction *sourceFunction,
        TZrStackValuePointer sourceFrameBase,
        TZrUInt32 sourceArgumentStartSlot,
        TZrSize argumentsCount) {
    if (state == ZR_NULL || calleeFunction == ZR_NULL || sourceFunction == ZR_NULL ||
        sourceFrameBase == ZR_NULL) {
        return;
    }

    for (TZrUInt32 index = 0u; index < calleeFunction->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *parameterLayout = &calleeFunction->frameSlotLayouts[index];
        const SZrFunctionFrameSlotLayout *sourceLayout;
        TZrUInt32 parameterIndex;
        TZrUInt32 sourceStackSlot;
        SZrTypeValue *byteSource = ZR_NULL;
        SZrTypeValue *denseSource;

        if (!parameterLayout->isParameter ||
            parameterLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            parameterLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue) ||
            (parameterLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS) != 0u) {
            continue;
        }

        parameterIndex = function_frame_layout_parameter_index_for_stack_slot(
                calleeFunction, parameterLayout->stackSlot);
        if (parameterIndex >= argumentsCount || sourceArgumentStartSlot > UINT32_MAX - parameterIndex) {
            continue;
        }

        sourceStackSlot = sourceArgumentStartSlot + parameterIndex;
        sourceLayout = ZrCore_Function_FindFrameSlotLayout(sourceFunction, sourceStackSlot);
        denseSource = ZrCore_Stack_GetValue(sourceFrameBase + sourceStackSlot);
        if (sourceLayout != ZR_NULL &&
            sourceLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE &&
            sourceLayout->byteSize >= (TZrUInt32)sizeof(SZrTypeValue)) {
            SZrStackFramePlace sourcePlace;

            if (ZrCore_Function_MakeFrameSlotPlace(state,
                                                   sourceFunction,
                                                   sourceFrameBase,
                                                   sourceStackSlot,
                                                   &sourcePlace)) {
                byteSource = (SZrTypeValue *)sourcePlace.address;
            }
        }

        if (byteSource != ZR_NULL &&
            (byteSource->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_SHARED ||
             byteSource->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_WEAK)) {
            ZrCore_Ownership_ReleaseValue(state, byteSource);
        }
        if (denseSource != ZR_NULL && denseSource != byteSource &&
            (byteSource == ZR_NULL || !ZrCore_Value_SlotsOverlapNoProfile(byteSource, denseSource)) &&
            (denseSource->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_SHARED ||
             denseSource->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_WEAK)) {
            ZrCore_Ownership_ReleaseValue(state, denseSource);
        }
    }
}

static ZR_FORCE_INLINE void function_copy_value_frame_parameters_from_call_window(
        SZrState *state,
        const SZrFunction *calleeFunction,
        TZrStackValuePointer calleeFunctionBase,
        TZrStackValuePointer callStackPointer,
        TZrSize argumentsCount,
        const SZrCallInfo *callInfo) {
    if (state == ZR_NULL || calleeFunction == ZR_NULL ||
        calleeFunctionBase == ZR_NULL || callStackPointer == ZR_NULL ||
        calleeFunction->frameSlotLayouts == ZR_NULL ||
        calleeFunction->frameSlotLayoutLength == 0u) {
        return;
    }

    if (callInfo != ZR_NULL &&
        callInfo->hasArgumentSourceFrame &&
        callInfo->argumentSourceFrameBase.valuePointer != ZR_NULL) {
        SZrFunction *sourceFunction =
                ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo->previous);
        if (sourceFunction != ZR_NULL &&
            ZrCore_Function_CopyValueFrameParametersFromFrame(state,
                                                              calleeFunction,
                                                              calleeFunctionBase + 1,
                                                              sourceFunction,
                                                              callInfo->argumentSourceFrameBase.valuePointer,
                                                              callInfo->argumentSourceStartSlot,
                                                              argumentsCount)) {
            function_release_value_frame_argument_source_owners(
                    state,
                    calleeFunction,
                    sourceFunction,
                    callInfo->argumentSourceFrameBase.valuePointer,
                    callInfo->argumentSourceStartSlot,
                    argumentsCount);
            return;
        }
    }

    (void)ZrCore_Function_CopyValueFrameParameters(state,
                                                   calleeFunction,
                                                   calleeFunctionBase + 1,
                                                   callStackPointer + 1,
                                                   argumentsCount);
}

static ZR_FORCE_INLINE void function_drop_inline_frame_values_for_function_if_available(SZrState *state,
                                                                                       const SZrFunction *function,
                                                                                       TZrStackValuePointer frameBase) {
    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL ||
        function->frameSlotLayouts == ZR_NULL ||
        function->frameSlotLayoutLength == 0u) {
        return;
    }

    (void)ZrCore_Function_DropInlineFrameValues(state,
                                                function,
                                                frameBase,
                                                ZrCore_Function_ResolvePrototypeFrameTypeLayout,
                                                state);
}

static ZR_FORCE_INLINE void function_drop_call_info_inline_frame_values_if_available(SZrState *state,
                                                                                     SZrCallInfo *callInfo) {
    SZrFunction *function;
    TZrStackValuePointer frameBase;

    if (state == ZR_NULL || callInfo == ZR_NULL) {
        return;
    }

    function = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo);
    frameBase = function_inline_frame_base_from_call_info(callInfo);
    function_drop_inline_frame_values_for_function_if_available(state, function, frameBase);
}

static ZR_FORCE_INLINE TZrBool function_is_constructor_meta_method(const SZrFunction *function) {
    TZrNativeString name;

    if (function == ZR_NULL || function->functionName == ZR_NULL) {
        return ZR_FALSE;
    }

    name = ZrCore_String_GetNativeString(function->functionName);
    return name != ZR_NULL && ZrCore_NativeString_Compare(name, "constructor") == 0;
}

static TZrBool function_copy_inline_receiver_to_untyped_call_window(
        SZrState *state,
        const SZrCallInfo *callInfo,
        const SZrFunction *calleeFunction,
        TZrStackValuePointer calleeFrameBase) {
    const SZrFunctionFrameSlotLayout *receiverLayout;
    SZrTypeValue materializedValue;
    SZrTypeValue *destination;

    if (state == ZR_NULL || callInfo == ZR_NULL || calleeFunction == ZR_NULL ||
        calleeFrameBase == ZR_NULL || callInfo->functionBase.valuePointer == ZR_NULL) {
        return ZR_FALSE;
    }

    receiverLayout = ZrCore_Function_FindFrameSlotLayout(calleeFunction, 0u);
    if (receiverLayout == ZR_NULL || !receiverLayout->isParameter ||
        receiverLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
        (receiverLayout->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS) != 0u) {
        return ZR_FALSE;
    }

    destination = ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer + 1);
    ZrCore_Value_ResetAsNull(&materializedValue);
    if (destination == ZR_NULL ||
        !ZrCore_Function_CopyFrameSlotInlineToObjectValue(state,
                                                          calleeFunction,
                                                          calleeFrameBase,
                                                          0u,
                                                          &materializedValue)) {
        return ZR_FALSE;
    }

    ZrCore_Value_Copy(state, destination, &materializedValue);
    ZrCore_Value_ResetAsNull(&materializedValue);
    return state->threadStatus == ZR_THREAD_STATUS_FINE;
}

TZrBool ZrCore_Function_TryCopyInlineReceiverParameterBack(SZrState *state,
                                                           const SZrCallInfo *callInfo) {
    SZrFunction *calleeFunction;
    SZrFunction *callerFunction;
    TZrStackValuePointer calleeFrameBase;
    TZrStackValuePointer callerFrameBase;
    TZrMemoryOffset destinationStackSlotOffset;
    TZrUInt32 destinationStackSlot;
    const SZrFunctionFrameSlotLayout *receiverLayout;
    const SZrFunctionFrameSlotLayout *destinationLayout;
    const SZrTypeLayout *receiverTypeLayout;
    const SZrTypeLayout *destinationTypeLayout;
    SZrTypeValue materializedValue;
    SZrTypeValue *denseDestination;
    SZrTypeValue *frameDestination = ZR_NULL;

    if (state == ZR_NULL ||
        callInfo == ZR_NULL ||
        callInfo->previous == ZR_NULL ||
        callInfo->functionBase.valuePointer == ZR_NULL) {
        return ZR_FALSE;
    }

    calleeFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, (SZrCallInfo *)callInfo);
    if (calleeFunction == ZR_NULL ||
        ZrCore_Function_HasDirectValueFrameSlotSummary(calleeFunction) ||
        function_is_constructor_meta_method(calleeFunction)) {
        return ZR_FALSE;
    }

    callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo->previous);
    calleeFrameBase = function_inline_frame_base_from_call_info(callInfo);
    if (callerFunction == ZR_NULL) {
        return function_copy_inline_receiver_to_untyped_call_window(
                state, callInfo, calleeFunction, calleeFrameBase);
    }
    callerFrameBase = callInfo->hasArgumentSourceFrame
                              ? callInfo->argumentSourceFrameBase.valuePointer
                              : function_inline_frame_base_from_call_info(callInfo->previous);
    if (calleeFrameBase == ZR_NULL || callerFrameBase == ZR_NULL) {
        return ZR_FALSE;
    }

    destinationStackSlotOffset = callInfo->hasArgumentSourceFrame
                                         ? (TZrMemoryOffset)callInfo->argumentSourceStartSlot
                                         : (callInfo->functionBase.valuePointer + 1) - callerFrameBase;
    if (destinationStackSlotOffset < 0 || destinationStackSlotOffset > UINT32_MAX) {
        return ZR_FALSE;
    }
    destinationStackSlot = (TZrUInt32)destinationStackSlotOffset;

    receiverLayout = ZrCore_Function_FindFrameSlotLayout(calleeFunction, 0u);
    destinationLayout = ZrCore_Function_FindFrameSlotLayout(callerFunction, destinationStackSlot);
    if (receiverLayout == ZR_NULL ||
        !receiverLayout->isParameter ||
        receiverLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT ||
        (receiverLayout->reserved0 &
         ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS) != 0u) {
        return ZR_FALSE;
    }

    if (destinationLayout != ZR_NULL &&
        destinationLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
        receiverTypeLayout =
                ZrCore_Function_ResolvePrototypeFrameTypeLayout(calleeFunction, receiverLayout->typeLayoutId, state);
        destinationTypeLayout =
                ZrCore_Function_ResolvePrototypeFrameTypeLayout(callerFunction, destinationLayout->typeLayoutId, state);
        if (!function_type_layouts_are_return_copy_compatible(
                    state, calleeFunction, receiverTypeLayout, callerFunction, destinationTypeLayout)) {
            return ZR_FALSE;
        }
        TZrBool copied = ZrCore_Function_CopyFrameSlotInline(state,
                                                             destinationTypeLayout,
                                                             callerFunction,
                                                             callerFrameBase,
                                                             destinationStackSlot,
                                                             calleeFunction,
                                                             calleeFrameBase,
                                                             0u);
        return copied;
    }

    ZrCore_Value_ResetAsNull(&materializedValue);
    if (!ZrCore_Function_CopyFrameSlotInlineToObjectValue(state,
                                                          calleeFunction,
                                                          calleeFrameBase,
                                                          0u,
                                                          &materializedValue)) {
        return ZR_FALSE;
    }

    denseDestination = ZrCore_Stack_GetValue(callerFrameBase + destinationStackSlot);
    if (destinationLayout != ZR_NULL &&
        destinationLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE &&
        destinationLayout->byteSize >= (TZrUInt32)sizeof(SZrTypeValue)) {
        SZrStackFramePlace destinationPlace;
        if (ZrCore_Function_MakeFrameSlotPlace(state,
                                               callerFunction,
                                               callerFrameBase,
                                               destinationStackSlot,
                                               &destinationPlace)) {
            frameDestination = (SZrTypeValue *)destinationPlace.address;
            ZrCore_Value_Copy(state, frameDestination, &materializedValue);
        }
    }

    if (denseDestination != ZR_NULL &&
        (frameDestination == ZR_NULL ||
         (denseDestination != frameDestination &&
          !ZrCore_Value_SlotsOverlapNoProfile(denseDestination, frameDestination)))) {
        ZrCore_Value_Copy(state, denseDestination, &materializedValue);
    }

    ZrCore_Value_ResetAsNull(&materializedValue);
    return ZR_TRUE;
}

void ZrCore_Function_TryCopyInlineConstructorReceiverBack(SZrState *state,
                                                          const SZrCallInfo *callInfo) {
    SZrFunction *calleeFunction;
    SZrFunction *callerFunction;
    TZrStackValuePointer calleeFrameBase;
    TZrStackValuePointer callerFrameBase;
    TZrMemoryOffset callerArgumentStartSlot;
    const SZrFunctionFrameSlotLayout *receiverLayout;
    const SZrFunctionFrameSlotLayout *destinationLayout;
    const SZrTypeLayout *receiverTypeLayout;
    const SZrTypeLayout *destinationTypeLayout;

    if (state == ZR_NULL || callInfo == ZR_NULL || callInfo->previous == ZR_NULL) {
        return;
    }

    calleeFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, (SZrCallInfo *)callInfo);
    if (ZrCore_Function_HasDirectValueFrameSlotSummary(calleeFunction) ||
        !function_is_constructor_meta_method(calleeFunction)) {
        return;
    }
    callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo->previous);
    calleeFrameBase = function_inline_frame_base_from_call_info(callInfo);
    if (callerFunction == ZR_NULL) {
        (void)function_copy_inline_receiver_to_untyped_call_window(
                state, callInfo, calleeFunction, calleeFrameBase);
        return;
    }
    callerFrameBase = callInfo->hasArgumentSourceFrame
                              ? callInfo->argumentSourceFrameBase.valuePointer
                              : function_inline_frame_base_from_call_info(callInfo->previous);
    if (calleeFunction == ZR_NULL ||
        calleeFrameBase == ZR_NULL ||
        callerFrameBase == ZR_NULL ||
        callInfo->functionBase.valuePointer == ZR_NULL) {
        return;
    }

    callerArgumentStartSlot = callInfo->hasArgumentSourceFrame
                                      ? (TZrMemoryOffset)callInfo->argumentSourceStartSlot
                                      : (callInfo->functionBase.valuePointer + 1) - callerFrameBase;
    if (callerArgumentStartSlot < 0 || callerArgumentStartSlot > UINT32_MAX) {
        return;
    }

    receiverLayout = ZrCore_Function_FindFrameSlotLayout(calleeFunction, 0u);
    destinationLayout = ZrCore_Function_FindFrameSlotLayout(callerFunction, (TZrUInt32)callerArgumentStartSlot);
    if (receiverLayout == ZR_NULL ||
        receiverLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
        return;
    }

    if (destinationLayout == ZR_NULL) {
        (void)function_copy_inline_receiver_to_untyped_call_window(
                state, callInfo, calleeFunction, calleeFrameBase);
        return;
    }

    if (destinationLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
        receiverTypeLayout =
                ZrCore_Function_ResolvePrototypeFrameTypeLayout(calleeFunction, receiverLayout->typeLayoutId, state);
        destinationTypeLayout =
                ZrCore_Function_ResolvePrototypeFrameTypeLayout(callerFunction, destinationLayout->typeLayoutId, state);
        if (!function_type_layouts_are_return_copy_compatible(
                    state, calleeFunction, receiverTypeLayout, callerFunction, destinationTypeLayout)) {
            return;
        }
        (void)ZrCore_Function_CopyFrameSlotInline(state,
                                                  destinationTypeLayout,
                                                  callerFunction,
                                                  callerFrameBase,
                                                  (TZrUInt32)callerArgumentStartSlot,
                                                  calleeFunction,
                                                  calleeFrameBase,
                                                  0u);
        return;
    }

    if (destinationLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE &&
        destinationLayout->byteSize >= (TZrUInt32)sizeof(SZrTypeValue)) {
        SZrStackFramePlace destinationPlace;
        SZrTypeValue materializedValue;

        ZrCore_Value_ResetAsNull(&materializedValue);
        if (ZrCore_Function_CopyFrameSlotInlineToObjectValue(state,
                                                             calleeFunction,
                                                             calleeFrameBase,
                                                             0u,
                                                             &materializedValue) &&
            ZrCore_Function_MakeFrameSlotPlace(state,
                                               callerFunction,
                                               callerFrameBase,
                                               (TZrUInt32)callerArgumentStartSlot,
                                               &destinationPlace)) {
            SZrTypeValue *frameDestination = (SZrTypeValue *)destinationPlace.address;
            SZrTypeValue *denseDestination = ZrCore_Stack_GetValue(callerFrameBase + callerArgumentStartSlot);

            ZrCore_Value_Copy(state, frameDestination, &materializedValue);
            /* Generated code reads the dense slot, as after a method call. */
            if (denseDestination != frameDestination &&
                !ZrCore_Value_SlotsOverlapNoProfile(denseDestination, frameDestination)) {
                ZrCore_Value_Copy(state, denseDestination, &materializedValue);
            }
        }
        ZrCore_Value_ResetAsNull(&materializedValue);
    }
}


static ZR_FORCE_INLINE TZrSize function_call_resolved_native_prepared_frame_with_argument_source(struct SZrState *state,
                                                                            TZrStackValuePointer stackPointer,
                                                                            TZrStackValuePointer preparedFunctionTop,
                                                                            TZrSize resultCount,
                                                                            FZrNativeFunction function,
                                                                            TZrStackValuePointer returnDestination,
                                                                            TZrStackValuePointer argumentSourceFrameBase,
                                                                            TZrUInt32 argumentSourceStartSlot) {
    TZrSize returnCount = 0;
    SZrCallInfo *callInfo = ZR_NULL;
    SZrFunctionStackAnchor callInfoBaseAnchor;
    SZrFunctionStackAnchor callInfoTopAnchor;
    SZrFunctionStackAnchor callInfoReturnAnchor;
    TZrBool hasReturnDestinationAnchor = ZR_FALSE;
    TZrUInt32 debugHookSignal;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(preparedFunctionTop != ZR_NULL);
    ZR_ASSERT(function != ZR_NULL);
    ZR_ASSERT(preparedFunctionTop >= state->stackTop.valuePointer);

    debugHookSignal = state->debugHookSignal;
    callInfo = function_acquire_call_info(state);
    if (ZR_UNLIKELY(callInfo == ZR_NULL)) {
        return 0;
    }
    function_init_native_call_info(state,
                                   callInfo,
                                   state->callInfoList,
                                   stackPointer,
                                   preparedFunctionTop,
                                   resultCount,
                                   returnDestination);
    if (argumentSourceFrameBase != ZR_NULL) {
        ZrCore_Function_SetCallInfoArgumentSourceFrame(callInfo, argumentSourceFrameBase, argumentSourceStartSlot);
    }
    state->callInfoList = callInfo;
    ZR_ASSERT(callInfo->functionTop.valuePointer <= state->stackTail.valuePointer);
    ZrCore_Function_StackAnchorInit(state, callInfo->functionBase.valuePointer, &callInfoBaseAnchor);
    ZrCore_Function_StackAnchorInit(state, callInfo->functionTop.valuePointer, &callInfoTopAnchor);
    if (callInfo->hasReturnDestination && callInfo->returnDestination != ZR_NULL) {
        ZrCore_Function_StackAnchorInit(state, callInfo->returnDestination, &callInfoReturnAnchor);
        hasReturnDestinationAnchor = ZR_TRUE;
    }
    if (ZR_UNLIKELY(debugHookSignal & ZR_DEBUG_HOOK_MASK_CALL)) {
        TZrInt32 argumentsCount = ZR_CAST_INT(state->stackTop.valuePointer - stackPointer);
        ZrCore_Debug_Hook(state,
                          ZR_DEBUG_HOOK_EVENT_CALL,
                          ZR_RUNTIME_DEBUG_HOOK_LINE_NONE,
                          1,
                          (TZrUInt32)argumentsCount);
    }
    ZR_THREAD_UNLOCK(state);
    returnCount = (state->executionBudget == ZR_NULL || ZrCore_ExecutionBudget_NativeEnter(state, ZR_FALSE)) ? function(state) : 0;
    ZR_THREAD_LOCK(state);
    if (ZR_UNLIKELY(state->executionBudget != ZR_NULL)) {
        state->executionBudget->countedNativeFrame = ZR_NULL;
        (void)ZrCore_ExecutionBudget_Poll(state, ZR_FALSE);
    }
    callInfo->functionBase.valuePointer = ZrCore_Function_StackAnchorRestore(state, &callInfoBaseAnchor);
    callInfo->functionTop.valuePointer = ZrCore_Function_StackAnchorRestore(state, &callInfoTopAnchor);
    if (hasReturnDestinationAnchor) {
        callInfo->returnDestination = ZrCore_Function_StackAnchorRestore(state, &callInfoReturnAnchor);
    }
    if ((state->threadStatus == ZR_THREAD_STATUS_FINE ||
         state->threadStatus == ZR_THREAD_STATUS_EXECUTION_TERMINATED) &&
        function_native_frame_has_pending_close_work(state, callInfo)) {
        TZrStackValuePointer returnTop = state->stackTop.valuePointer;
        if (state->stackTop.valuePointer < callInfo->functionTop.valuePointer) {
            state->stackTop.valuePointer = callInfo->functionTop.valuePointer;
        }
        // Native thunks can synthesize VM-like closures that capture stack slots.
        // Close any remaining open upvalues here before PostCall recycles the frame.
        ZrCore_Closure_CloseClosure(state,
                                    callInfo->functionBase.valuePointer + 1,
                                    ZR_THREAD_STATUS_INVALID,
                                    ZR_FALSE);
        state->stackTop.valuePointer = returnTop;
    }
    ZR_STACK_CHECK_CALL_INFO_STACK_COUNT(state, returnCount);
    ZrCore_Function_PostCall(state, callInfo, returnCount);
    return returnCount;
}

static ZR_FORCE_INLINE TZrSize function_call_resolved_native_prepared_frame(
        SZrState *state, TZrStackValuePointer stackPointer,
        TZrStackValuePointer preparedFunctionTop, TZrSize resultCount,
        FZrNativeFunction function, TZrStackValuePointer returnDestination) {
    return function_call_resolved_native_prepared_frame_with_argument_source(
            state, stackPointer, preparedFunctionTop, resultCount, function,
            returnDestination, ZR_NULL, 0u);
}

static ZR_FORCE_INLINE TZrBool function_can_use_resolved_native_single_result_fast_path(
        TZrUInt32 debugHookSignal,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination) {
    ZR_UNUSED_PARAMETER(returnDestination);
    return debugHookSignal == 0u && resultCount == 1u;
}

static ZR_FORCE_INLINE void function_init_stack_local_native_call_info(
        SZrState *state,
        SZrCallInfo *callInfo,
        SZrCallInfo *previous,
        TZrStackValuePointer basePointer,
        TZrStackValuePointer topPointer) {
    ZR_ASSERT(callInfo != ZR_NULL);
    ZR_ASSERT(basePointer != ZR_NULL);
    ZR_ASSERT(topPointer != ZR_NULL);

    function_init_call_info_common(state,
                                   callInfo,
                                   previous,
                                   basePointer,
                                   topPointer,
                                   1u);
    function_reinitialize_native_call_info_runtime_state(callInfo, ZR_NULL);
    callInfo->next = previous != ZR_NULL ? previous->next : ZR_NULL;
}

static ZR_FORCE_INLINE void function_restore_stack_local_call_info_next_link(
        SZrCallInfo *callInfo) {
    if (callInfo == ZR_NULL || callInfo->previous == ZR_NULL) {
        return;
    }

    callInfo->previous->next = callInfo->next;
}

static ZR_FORCE_INLINE TZrBool function_native_frame_has_pending_close_work(
        const SZrState *state,
        const SZrCallInfo *callInfo) {
    TZrStackValuePointer frameBase;

    if (state == ZR_NULL || callInfo == ZR_NULL || callInfo->functionBase.valuePointer == ZR_NULL) {
        return ZR_FALSE;
    }

    frameBase = callInfo->functionBase.valuePointer + 1;
    if (ZrCore_Closure_HasOpenStackValueInRange(state, frameBase, callInfo->functionTop.valuePointer)) {
        return ZR_TRUE;
    }

    return state->toBeClosedValueList.valuePointer >= frameBase;
}

static ZR_FORCE_INLINE TZrSize function_call_resolved_native_prepared_frame_single_result_fast(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        TZrStackValuePointer preparedFunctionTop,
        FZrNativeFunction function,
        TZrStackValuePointer returnDestination) {
    TZrSize returnCount = 0;
    SZrCallInfo stackLocalCallInfo;
    SZrCallInfo *callInfo = &stackLocalCallInfo;
    SZrCallInfo *previousCallInfo;
    SZrFunctionStackAnchor returnDestinationAnchor;
    TZrBool hasReturnDestinationAnchor = ZR_FALSE;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(preparedFunctionTop != ZR_NULL);
    ZR_ASSERT(function != ZR_NULL);
    ZR_ASSERT(preparedFunctionTop >= state->stackTop.valuePointer);
    ZR_ASSERT(state->callInfoList != ZR_NULL);

    previousCallInfo = state->callInfoList;
    function_init_stack_local_native_call_info(state,
                                               callInfo,
                                               previousCallInfo,
                                               stackPointer,
                                               preparedFunctionTop);
    if (returnDestination != ZR_NULL) {
        ZrCore_Function_StackAnchorInit(state, returnDestination, &returnDestinationAnchor);
        hasReturnDestinationAnchor = ZR_TRUE;
    }
    state->callInfoList = callInfo;
    ZR_ASSERT(callInfo->functionTop.valuePointer <= state->stackTail.valuePointer);

    ZR_THREAD_UNLOCK(state);
    returnCount = (state->executionBudget == ZR_NULL || ZrCore_ExecutionBudget_NativeEnter(state, ZR_FALSE)) ? function(state) : 0;
    ZR_THREAD_LOCK(state);
    if (ZR_UNLIKELY(state->executionBudget != ZR_NULL)) {
        state->executionBudget->countedNativeFrame = ZR_NULL;
        (void)ZrCore_ExecutionBudget_Poll(state, ZR_FALSE);
    }

    if ((state->threadStatus == ZR_THREAD_STATUS_FINE ||
         state->threadStatus == ZR_THREAD_STATUS_EXECUTION_TERMINATED) &&
        function_native_frame_has_pending_close_work(state, callInfo)) {
        TZrStackValuePointer returnTop = state->stackTop.valuePointer;
        if (state->stackTop.valuePointer < callInfo->functionTop.valuePointer) {
            state->stackTop.valuePointer = callInfo->functionTop.valuePointer;
        }
        ZrCore_Closure_CloseClosure(state,
                                    callInfo->functionBase.valuePointer + 1,
                                    ZR_THREAD_STATUS_INVALID,
                                    ZR_FALSE);
        state->stackTop.valuePointer = returnTop;
    }

    ZR_STACK_CHECK_CALL_INFO_STACK_COUNT(state, returnCount);
    if (ZR_LIKELY(callInfo->callStatus == ZR_CALL_STATUS_NATIVE_CALL &&
                  callInfo->functionBase.valuePointer != ZR_NULL)) {
        TZrStackValuePointer target = callInfo->functionBase.valuePointer;
        TZrStackValuePointer returnSource = returnCount > 0 ? state->stackTop.valuePointer - returnCount : ZR_NULL;
        if (hasReturnDestinationAnchor) {
            returnDestination = ZrCore_Function_StackAnchorRestore(state, &returnDestinationAnchor);
            target = returnDestination;
        }
        function_drop_call_info_inline_frame_values_if_available(state, callInfo);
        if (returnCount == 0) {
            SZrTypeValue *targetFrameValue = function_get_frame_return_destination_value(state, callInfo, target);
            SZrTypeValue *targetStackValue = ZrCore_Stack_GetValue(target);
            TZrBool frameOverlapsStack = (TZrBool)(targetFrameValue != ZR_NULL &&
                                                   targetFrameValue != targetStackValue &&
                                                   ZrCore_Value_SlotsOverlapNoProfile(targetFrameValue,
                                                                                      targetStackValue));
            if (frameOverlapsStack) {
                ZrCore_Value_ResetAsNull(targetFrameValue);
            } else {
                ZrCore_Value_ResetAsNull(targetStackValue);
                if (targetFrameValue != ZR_NULL && targetFrameValue != targetStackValue) {
                    ZrCore_Value_ResetAsNull(targetFrameValue);
                }
            }
        } else if (returnSource != target) {
            SZrTypeValue *targetFrameValue = function_get_frame_return_destination_value(state, callInfo, target);
            SZrTypeValue *targetStackValue = ZrCore_Stack_GetValue(target);
            TZrBool frameOverlapsStack = (TZrBool)(targetFrameValue != ZR_NULL &&
                                                   targetFrameValue != targetStackValue &&
                                                   ZrCore_Value_SlotsOverlapNoProfile(targetFrameValue,
                                                                                      targetStackValue));
            const SZrTypeValue *returnSourceValue = ZrCore_Stack_GetValue(returnSource);
            if (targetFrameValue != ZR_NULL) {
                function_copy_value_slot_allowing_overlap_no_profile(state, targetFrameValue, returnSourceValue);
            }
            if (!frameOverlapsStack) {
                ZrCore_Stack_CopyValue(state,
                                       target,
                                       returnSourceValue);
            }
        }
        state->stackTop.valuePointer = target + 1;
        state->callInfoList = callInfo->previous;
        function_restore_stack_local_call_info_next_link(callInfo);
        return returnCount;
    }

    ZrCore_Function_PostCall(state, callInfo, returnCount);
    function_restore_stack_local_call_info_next_link(callInfo);
    return returnCount;
}

static ZR_FORCE_INLINE TZrSize function_pre_call_native(struct SZrState *state,
                                                        TZrStackValuePointer stackPointer,
                                                        TZrSize resultCount,
                                                        FZrNativeFunction function,
                                                        TZrStackValuePointer returnDestination) {
    TZrStackValuePointer previousTop;
    TZrStackValuePointer preparedFunctionTop;

    function_restore_call_pointers_after_stack_check(
            state,
            ZR_STACK_NATIVE_CALL_RESERVED_MIN,
            state->stackTop.valuePointer,
            &stackPointer,
            &returnDestination);
    previousTop = state != ZR_NULL ? state->stackTop.valuePointer : ZR_NULL;
    preparedFunctionTop = state->stackTop.valuePointer + ZR_STACK_NATIVE_CALL_RESERVED_MIN;
    if (previousTop != ZR_NULL) {
        function_reset_stack_slots_to_null(previousTop, preparedFunctionTop);
    }

    return function_call_resolved_native_prepared_frame(
            state,
            stackPointer,
            preparedFunctionTop,
            resultCount,
            function,
            returnDestination);
}

static ZR_FORCE_INLINE TZrBool function_prepare_vm_callable_value(SZrState *state,
                                                                  TZrStackValuePointer stackPointer,
                                                                  SZrTypeValue **ioValue,
                                                                  SZrFunction **outFunction);

static ZR_FORCE_INLINE SZrCallInfo *function_pre_call_vm(struct SZrState *state,
                                                         TZrStackValuePointer stackPointer,
                                                         TZrSize resultCount,
                                                         TZrStackValuePointer returnDestination,
                                                         SZrFunction *function);

static TZrStackValuePointer function_get_meta_call(SZrState *state, TZrStackValuePointer stackPointer) {
    function_restore_call_pointers_after_stack_check(state, 1, state->stackTop.valuePointer, &stackPointer, ZR_NULL);
    SZrTypeValue *value = ZrCore_Stack_GetValue(stackPointer);
    SZrMeta *metaValue = ZrCore_Value_GetMeta(state, value, ZR_META_CALL);
    if (ZR_UNLIKELY(metaValue == ZR_NULL)) {
        // todo: throw error: no call meta found
        ZrCore_Debug_CallError(state, value);
    }
    for (TZrStackValuePointer p = state->stackTop.valuePointer; p > stackPointer; p--) {
        ZrCore_Stack_CopyValue(state, p, ZrCore_Stack_GetValue(p - 1));
    }
    state->stackTop.valuePointer++;
    ZrCore_Value_InitAsRawObject(state, value, ZR_CAST_RAW_OBJECT_AS_SUPER(metaValue->function));
    return stackPointer;
}

TZrBool ZrCore_Function_TryReuseTailVmCall(struct SZrState *state,
                                     struct SZrCallInfo *callInfo,
                                     TZrStackValuePointer stackPointer) {
    SZrTypeValue *value;
    SZrFunction *function;
    SZrFunction *previousFunction;
    TZrStackValuePointer reuseBase;
    TZrSize callValueCount;
    TZrSize argumentsCount;
    TZrSize parametersCount;
    TZrSize previousStackSize;
    TZrSize frameStorageSlotCount;
    TZrStackValuePointer effectiveReturnDestination;
    EZrCallStatus preservedCallStatus;
    TZrUInt32 debugHookSignal;

    if (state == ZR_NULL || callInfo == ZR_NULL || stackPointer == ZR_NULL) {
        return ZR_FALSE;
    }

    value = ZrCore_Stack_GetValue(stackPointer);
    if (value == ZR_NULL) {
        return ZR_FALSE;
    }
    previousFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo);

    if (ZR_LIKELY(value->type == ZR_VALUE_TYPE_CLOSURE)) {
        if (value->isNative) {
            return ZR_FALSE;
        }
        function = function_try_get_vm_closure_function(state, value);
        if (function == ZR_NULL) {
            return ZR_FALSE;
        }
    } else if (value->type == ZR_VALUE_TYPE_FUNCTION && !value->isNative) {
        function = function_try_prepare_cached_stateless_function_value(state, value);
        if (function == ZR_NULL &&
            !function_prepare_vm_callable_value(state, stackPointer, &value, &function)) {
            return ZR_FALSE;
        }
    } else if (value->isNative || !function_prepare_vm_callable_value(state, stackPointer, &value, &function)) {
        return ZR_FALSE;
    }

    if (function->hasVariableArguments || function_precall_has_inline_frame_parameters(function)) {
        return ZR_FALSE;
    }

    reuseBase = callInfo->functionBase.valuePointer;
    callValueCount = ZR_CAST_INT64(state->stackTop.valuePointer - stackPointer);
    argumentsCount = callValueCount - 1;
    parametersCount = function->parameterCount;
    previousStackSize = (TZrSize)(callInfo->functionTop.valuePointer - reuseBase - 1);
    frameStorageSlotCount = ZrCore_Function_GetFrameStorageSlotCount(function);
    effectiveReturnDestination = callInfo->hasReturnDestination
                                         ? callInfo->returnDestination
                                         : callInfo->functionBase.valuePointer;
    preservedCallStatus = callInfo->callStatus;
    debugHookSignal = state->debugHookSignal;

    if (state->stackTop.valuePointer < callInfo->functionTop.valuePointer) {
        state->stackTop.valuePointer = callInfo->functionTop.valuePointer;
    }
    ZrCore_Closure_CloseStackValue(state, callInfo->functionBase.valuePointer + 1);
    function_drop_call_info_inline_frame_values_if_available(state, callInfo);

    if (stackPointer != reuseBase) {
        for (TZrSize index = 0; index < callValueCount; index++) {
            ZrCore_Stack_CopyValue(state, reuseBase + index, ZrCore_Stack_GetValue(stackPointer + index));
        }
        stackPointer = reuseBase;
    }
    state->stackTop.valuePointer = stackPointer + callValueCount;

    function_restore_call_pointers_after_stack_check(
            state,
            frameStorageSlotCount + 1,
            stackPointer,
            &stackPointer,
            &effectiveReturnDestination);

    callInfo->functionBase.valuePointer = stackPointer;
    callInfo->functionTop.valuePointer = stackPointer + 1 + frameStorageSlotCount;
    function_assign_debug_frame_generation(state, callInfo);
    function_reinitialize_vm_call_info_runtime_state(callInfo,
                                                     preservedCallStatus,
                                                     effectiveReturnDestination,
                                                     function->instructionsList,
                                                     function_debug_trap_from_hook_signal(debugHookSignal));
    function_set_call_info_frame_storage_slot_count(
            callInfo, frameStorageSlotCount);
    callInfo->metadataFunction = function;
    state->callInfoList = callInfo;
    function_reuse_vm_frame_slots(state,
                                  stackPointer,
                                  previousFunction,
                                  argumentsCount,
                                  previousStackSize,
                                  frameStorageSlotCount);
    (void)ZrCore_Function_CopyValueFrameParameters(state, function, stackPointer + 1, stackPointer + 1, argumentsCount);
    ZrCore_Function_InitializeFrameLayoutStorage(state, stackPointer, function, argumentsCount);
    state->stackTop.valuePointer = stackPointer + 1 + parametersCount;

    ZR_ASSERT(callInfo->functionTop.valuePointer <= state->stackTail.valuePointer);
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool function_materialize_function_value_as_closure(SZrState *state,
                                                                               TZrStackValuePointer stackPointer,
                                                                               SZrTypeValue **ioValue,
                                                                               SZrFunction *function) {
    SZrClosure *closure;
    SZrTypeValue *value;
    SZrFunctionStackAnchor stackPointerAnchor;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(ioValue != ZR_NULL);
    ZR_ASSERT(*ioValue != ZR_NULL);
    ZR_ASSERT(function != ZR_NULL);

    ZrCore_Function_StackAnchorInit(state, stackPointer, &stackPointerAnchor);
    closure = ZrCore_Closure_New(state, 0);
    if (closure == ZR_NULL) {
        return ZR_FALSE;
    }

    stackPointer = ZrCore_Function_StackAnchorRestore(state, &stackPointerAnchor);
    value = ZrCore_Stack_GetValue(stackPointer);
    ZR_ASSERT(value != ZR_NULL);
    closure->function = function;
    function_write_vm_closure_value(state, value, closure);
    *ioValue = value;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool function_materialize_zero_capture_function_value_as_cached_closure(
        SZrState *state,
        TZrStackValuePointer stackPointer,
        SZrTypeValue **ioValue,
        SZrFunction *function) {
    SZrClosure *closure;
    SZrTypeValue *value;
    SZrFunctionStackAnchor stackPointerAnchor;
    TZrBool hasStackPointerAnchor = ZR_FALSE;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(ioValue != ZR_NULL);
    ZR_ASSERT(*ioValue != ZR_NULL);
    ZR_ASSERT(function != ZR_NULL);
    ZR_ASSERT(function->closureValueLength == 0);

    closure = function->cachedStatelessClosure;
    if (closure == ZR_NULL) {
        ZrCore_Function_StackAnchorInit(state, stackPointer, &stackPointerAnchor);
        hasStackPointerAnchor = ZR_TRUE;

        closure = ZrCore_Closure_New(state, 0);
        if (closure == ZR_NULL) {
            return ZR_FALSE;
        }

        closure->function = function;
        function->cachedStatelessClosure = closure;
        ZrCore_RawObject_Barrier(state,
                                 ZR_CAST_RAW_OBJECT_AS_SUPER(function),
                                 ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    }

    if (hasStackPointerAnchor) {
        stackPointer = ZrCore_Function_StackAnchorRestore(state, &stackPointerAnchor);
    }

    value = ZrCore_Stack_GetValue(stackPointer);
    if (value == ZR_NULL) {
        return ZR_FALSE;
    }

    function_write_vm_closure_value(state, value, closure);
    *ioValue = value;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE void function_write_vm_closure_value(SZrState *state,
                                                            SZrTypeValue *value,
                                                            SZrClosure *closure) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);
    ZR_ASSERT(closure != ZR_NULL);

    ZrCore_Value_InitAsRawObject(state, value, ZR_CAST_RAW_OBJECT_AS_SUPER(closure));
    value->type = ZR_VALUE_TYPE_CLOSURE;
    value->isGarbageCollectable = ZR_TRUE;
    value->isNative = ZR_FALSE;
}

static ZR_FORCE_INLINE SZrRawObject *function_refresh_forwarded_raw_object(SZrRawObject *rawObject) {
    SZrRawObject *forwardedObject;

    if (rawObject == ZR_NULL) {
        return ZR_NULL;
    }

    forwardedObject = (SZrRawObject *)rawObject->garbageCollectMark.forwardingAddress;
    return forwardedObject != ZR_NULL ? forwardedObject : rawObject;
}

static ZR_FORCE_INLINE SZrFunction *function_refresh_forwarded_vm_function_value(SZrState *state,
                                                                                 SZrTypeValue *value) {
    SZrRawObject *rawObject;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);

    if (value->type != ZR_VALUE_TYPE_FUNCTION || value->isNative || value->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    rawObject = function_refresh_forwarded_raw_object(value->value.object);
    if (rawObject == ZR_NULL || rawObject->type != ZR_RAW_OBJECT_TYPE_FUNCTION) {
        return ZR_NULL;
    }

    value->value.object = rawObject;
    return ZR_CAST_FUNCTION(state, rawObject);
}

static ZR_FORCE_INLINE SZrFunction *function_try_get_vm_closure_function(SZrState *state,
                                                                         const SZrTypeValue *value) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);
    ZR_ASSERT(value->type == ZR_VALUE_TYPE_CLOSURE);
    ZR_ASSERT(!value->isNative);

    return ZrCore_Closure_GetMetadataFunctionFromValue(state, value);
}

static ZR_FORCE_INLINE SZrFunction *function_try_prepare_cached_stateless_function_value(
        SZrState *state,
        SZrTypeValue *value) {
    SZrFunction *function;
    SZrClosure *closure;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);
    ZR_ASSERT(value->type == ZR_VALUE_TYPE_FUNCTION);
    ZR_ASSERT(!value->isNative);

    function = function_refresh_forwarded_vm_function_value(state, value);
    if (function == ZR_NULL || function->closureValueLength != 0) {
        return ZR_NULL;
    }

    closure = function->cachedStatelessClosure;
    if (closure == ZR_NULL || closure->function != function) {
        return ZR_NULL;
    }

    function_write_vm_closure_value(state, value, closure);
    return function;
}

static ZR_FORCE_INLINE TZrBool function_prepare_vm_callable_value(SZrState *state,
                                                                  TZrStackValuePointer stackPointer,
                                                                  SZrTypeValue **ioValue,
                                                                  SZrFunction **outFunction) {
    SZrTypeValue *value;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(ioValue != ZR_NULL);
    ZR_ASSERT(*ioValue != ZR_NULL);
    ZR_ASSERT(outFunction != ZR_NULL);

    *outFunction = ZR_NULL;
    value = *ioValue;

    switch (value->type) {
        case ZR_VALUE_TYPE_FUNCTION: {
            SZrFunction *function;

            ZR_ASSERT(!value->isNative);
            function = function_try_prepare_cached_stateless_function_value(state, value);
            if (function != ZR_NULL) {
                *ioValue = value;
                *outFunction = function;
                return ZR_TRUE;
            }

            function = function_refresh_forwarded_vm_function_value(state, value);
            if (function == ZR_NULL) {
                return ZR_FALSE;
            }
            if (function->closureValueLength == 0) {
                if (!function_materialize_zero_capture_function_value_as_cached_closure(
                            state,
                            stackPointer,
                            ioValue,
                            function)) {
                    return ZR_FALSE;
                }
            } else if (!function_materialize_function_value_as_closure(state, stackPointer, ioValue, function)) {
                return ZR_FALSE;
            }
            *outFunction = function;
            return ZR_TRUE;
        }

        case ZR_VALUE_TYPE_CLOSURE: {
            ZR_ASSERT(!value->isNative);
            *outFunction = function_try_get_vm_closure_function(state, value);
            if (*outFunction == ZR_NULL) {
                return ZR_FALSE;
            }

            *ioValue = value;
            return ZR_TRUE;
        }

        default:
            return ZR_FALSE;
    }
}

static ZR_FORCE_INLINE SZrCallInfo *function_pre_call_dispatch(struct SZrState *state,
                                                               TZrStackValuePointer stackPointer,
                                                               SZrTypeValue *value,
                                                               TZrSize resultCount,
                                                               TZrStackValuePointer returnDestination) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(value != ZR_NULL);

    if (ZR_LIKELY(value->type == ZR_VALUE_TYPE_CLOSURE)) {
        SZrFunction *function;

        if (value->isNative) {
            SZrClosureNative *native = ZR_CAST_NATIVE_CLOSURE(state, value->value.object);
            function_pre_call_native(state,
                                     stackPointer,
                                     resultCount,
                                     native->nativeFunction,
                                     returnDestination);
            return ZR_NULL;
        }

        function = function_try_get_vm_closure_function(state, value);
        if (function == ZR_NULL) {
            return ZR_NULL;
        }
        return function_pre_call_vm(state, stackPointer, resultCount, returnDestination, function);
    }

    if (value->type == ZR_VALUE_TYPE_FUNCTION && !value->isNative) {
        SZrFunction *function = function_try_prepare_cached_stateless_function_value(state, value);
        if (ZR_LIKELY(function != ZR_NULL)) {
            return function_pre_call_vm(state, stackPointer, resultCount, returnDestination, function);
        }
    }

    do {
        switch (value->type) {
            case ZR_VALUE_TYPE_FUNCTION:
            case ZR_VALUE_TYPE_CLOSURE: {
                if (value->isNative) {
                    SZrClosureNative *native = ZR_CAST_NATIVE_CLOSURE(state, value->value.object);
                    function_pre_call_native(state,
                                             stackPointer,
                                             resultCount,
                                             native->nativeFunction,
                                             returnDestination);
                    return ZR_NULL;
                }
                {
                    SZrFunction *function = ZR_NULL;
                    SZrFunctionStackAnchor stackPointerAnchor;

                    ZrCore_Function_StackAnchorInit(state, stackPointer, &stackPointerAnchor);
                    if (!function_prepare_vm_callable_value(state, stackPointer, &value, &function)) {
                        return ZR_NULL;
                    }
                    stackPointer = ZrCore_Function_StackAnchorRestore(state, &stackPointerAnchor);
                    return function_pre_call_vm(state, stackPointer, resultCount, returnDestination, function);
                }
            } break;
            case ZR_VALUE_TYPE_NATIVE_POINTER: {
                FZrNativeFunction native = ZR_CAST_FUNCTION_POINTER(value);
                function_pre_call_native(state, stackPointer, resultCount, native, returnDestination);
                return ZR_NULL;
            } break;
            case ZR_VALUE_TYPE_NATIVE_DATA: {
                return ZR_NULL;
            } break;
            default: {
                // todo: use CALL meta
                stackPointer = function_get_meta_call(state, stackPointer);
                value = ZrCore_Stack_GetValue(stackPointer);
            } break;
        }
    } while (ZR_TRUE);
}

static ZR_FORCE_INLINE SZrCallInfo *function_pre_call_vm(struct SZrState *state,
                                                         TZrStackValuePointer stackPointer,
                                                         TZrSize resultCount,
                                                         TZrStackValuePointer returnDestination,
                                                         SZrFunction *function) {
    TZrSize argumentsCount;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(function != ZR_NULL);

    argumentsCount = ZR_CAST_INT64(state->stackTop.valuePointer - stackPointer) - 1;
    return function_pre_call_resolved_vm(
            state,
            stackPointer,
            function,
            argumentsCount,
            resultCount,
            returnDestination);
}

static ZR_FORCE_INLINE SZrCallInfo *function_pre_call_resolved_vm(struct SZrState *state,
                                                                  TZrStackValuePointer stackPointer,
                                                                  SZrFunction *function,
                                                                  TZrSize argumentsCount,
                                                                  TZrSize resultCount,
                                                                  TZrStackValuePointer returnDestination) {
    return function_pre_call_resolved_vm_internal(
            state,
            stackPointer,
            function,
            argumentsCount,
            resultCount,
            returnDestination,
            ZR_FALSE,
            ZR_NULL,
            0u,
            ZR_FALSE,
            ZR_NULL,
            0u,
            ZR_FALSE);
}

/* A script function finds the error pending after the call, so its catch blocks can handle it. */
static void function_raise_stack_overflow(SZrState *state, SZrCallInfo *caller) {
    static const TZrChar message[] = "stack overflow";
    SZrString *text;
    SZrTypeValue payload;

    if (!ZrCore_CallInfo_IsNative(caller)) {
        text = ZrCore_String_CreateFromNative(state, (TZrNativeString)message);
        if (text != ZR_NULL) {
            ZrCore_Value_InitAsRawObject(state, &payload, ZR_CAST_RAW_OBJECT_AS_SUPER(text));
            payload.type = ZR_VALUE_TYPE_STRING;
            if (ZrCore_Exception_NormalizeThrownValue(state, &payload, caller, ZR_THREAD_STATUS_RUNTIME_ERROR)) {
                return;
            }
        }
    }
    ZrCore_Debug_RunError(state, "%s", message);
}

static ZR_FORCE_INLINE SZrCallInfo *function_pre_call_resolved_vm_internal(struct SZrState *state,
                                                                           TZrStackValuePointer stackPointer,
                                                                           SZrFunction *function,
                                                                           TZrSize argumentsCount,
                                                                           TZrSize resultCount,
                                                                           TZrStackValuePointer returnDestination,
                                                                           TZrBool stackTopPrepared,
                                                                           TZrStackValuePointer argumentSourceFrameBase,
                                                                           TZrUInt32 argumentSourceStartSlot,
                                                                           TZrBool hasArgumentSourceFrame,
                                                                           TZrStackValuePointer receiverSourceFrameBase,
                                                                           TZrUInt32 receiverSourceSlot,
                                                                           TZrBool hasReceiverSourceFrame) {
    SZrCallInfo *callInfo;
    SZrCallInfo *previousCallInfo;
    TZrSize parametersCount;
    TZrSize stackSize;
    TZrSize frameStorageSlotCount;
    TZrSize entryClearStackSize;
    TZrStackValuePointer argumentTop;
    TZrUInt32 cachedEntryClearStackSizePlusOne;
    TZrUInt32 exactArgsClearStackSizePlusOne;
    TZrUInt32 debugHookSignal;
    SZrFunctionStackAnchor argumentSourceFrameBaseAnchor;
    SZrFunctionStackAnchor receiverSourceFrameBaseAnchor;
    SZrFunctionCallInfoStackAnchors callInfoAnchors;
    TZrBool hasArgumentSourceFrameAnchor = ZR_FALSE;
    TZrBool hasReceiverSourceFrameAnchor = ZR_FALSE;
    SZrObject *restArray = ZR_NULL;
    TZrSize restRootDepth = 0u;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(function != ZR_NULL);

    parametersCount = function->parameterCount;
    stackSize = function->stackSize;
    frameStorageSlotCount = ZrCore_Function_GetFrameStorageSlotCount(function);
    cachedEntryClearStackSizePlusOne =
            (TZrUInt32)function_resolve_vm_entry_clear_stack_size(function) + 1u;
    debugHookSignal = state->debugHookSignal;
    argumentTop = stackPointer + 1 + argumentsCount;
    exactArgsClearStackSizePlusOne = (TZrUInt32)argumentsCount + 1u;
    previousCallInfo = state->callInfoList;

    if (ZR_LIKELY(stackTopPrepared)) {
        ZR_ASSERT(state->stackTop.valuePointer == argumentTop);
    } else {
        state->stackTop.valuePointer = argumentTop;
    }

    if (ZR_LIKELY(debugHookSignal == 0u && !function->hasVariableArguments &&
                  parametersCount == argumentsCount &&
                  cachedEntryClearStackSizePlusOne == exactArgsClearStackSizePlusOne &&
                  !function_precall_has_inline_frame_parameters(function) &&
                  state->stackTail.valuePointer - stackPointer >= (TZrMemoryOffset)(frameStorageSlotCount + 1u))) {
        callInfo = previousCallInfo->next;
        if (ZR_UNLIKELY(callInfo == ZR_NULL)) {
            callInfo = ZrCore_CallInfo_Extend(state);
        }
        if (ZR_UNLIKELY(callInfo == ZR_NULL)) {
            return ZR_NULL;
        }

        function_init_vm_call_info_exact_args_steady_state_inline(callInfo,
                                                                  previousCallInfo,
                                                                  stackPointer,
                                                                  stackPointer + 1 + frameStorageSlotCount,
                                                                  resultCount,
                                                                  returnDestination,
                                                                  frameStorageSlotCount,
                                                                  function->instructionsList);
        callInfo->metadataFunction = function;
        if (hasArgumentSourceFrame) {
            ZrCore_Function_SetCallInfoArgumentSourceFrame(callInfo,
                                                           argumentSourceFrameBase,
                                                           argumentSourceStartSlot);
        }
        state->callInfoList = callInfo;
        function_initialize_vm_frame_storage_padding(stackPointer, stackSize, frameStorageSlotCount);
        function_call_info_stack_anchors_init(state, callInfo, &callInfoAnchors);
        function_copy_value_frame_parameters_from_call_window(state,
                                                              function,
                                                              stackPointer,
                                                              stackPointer,
                                                              argumentsCount,
                                                              callInfo);
        function_call_info_stack_anchors_restore_and_reanchor(state, callInfo, &callInfoAnchors, &stackPointer);
        ZrCore_Function_InitializeFrameLayoutStorage(state, stackPointer, function, argumentsCount);
        function_call_info_stack_anchors_restore_and_reanchor(state, callInfo, &callInfoAnchors, &stackPointer);
        if (!function_prepare_inline_frame_parameters(
                    state,
                    function,
                    stackPointer,
                    callInfo,
                    hasReceiverSourceFrame,
                    receiverSourceFrameBase,
                    receiverSourceSlot)) {
            function_call_info_stack_anchors_restore_and_reanchor(
                    state, callInfo, &callInfoAnchors, &stackPointer);
            (void)ZrCore_Function_DropInlineFrameValues(
                    state,
                    function,
                    stackPointer + 1,
                    ZrCore_Function_ResolvePrototypeFrameTypeLayout,
                    state);
            function_call_info_stack_anchors_restore(state, callInfo, &callInfoAnchors);
            state->callInfoList = previousCallInfo;
            ZrCore_Debug_RunError(state, "FUNCTION_PRECALL: failed to bind inline receiver/parameters for '%s'",
                                 function->functionName != ZR_NULL
                                         ? ZrCore_String_GetNativeString(function->functionName) : "<anonymous>");
            return ZR_NULL;
        }
        function_call_info_stack_anchors_restore(state, callInfo, &callInfoAnchors);
        ZR_ASSERT(callInfo->functionTop.valuePointer <= state->stackTail.valuePointer);
        return callInfo;
    }

    if (hasArgumentSourceFrame && argumentSourceFrameBase != ZR_NULL) {
        ZrCore_Function_StackAnchorInit(state, argumentSourceFrameBase, &argumentSourceFrameBaseAnchor);
        hasArgumentSourceFrameAnchor = ZR_TRUE;
    }
    if (hasReceiverSourceFrame && receiverSourceFrameBase != ZR_NULL) {
        ZrCore_Function_StackAnchorInit(state, receiverSourceFrameBase, &receiverSourceFrameBaseAnchor);
        hasReceiverSourceFrameAnchor = ZR_TRUE;
    }
    if (ZR_UNLIKELY(state->stackTail.valuePointer - stackPointer < (TZrMemoryOffset)(frameStorageSlotCount + 1u)) &&
        (TZrSize)(stackPointer - state->stackBase.valuePointer) + frameStorageSlotCount + 1u > ZR_VM_MAX_CALL_STACK) {
        function_raise_stack_overflow(state, previousCallInfo);
        return ZR_NULL;
    }
    function_restore_call_pointers_after_stack_check(
            state,
            frameStorageSlotCount + 1,
            stackPointer,
            &stackPointer,
            &returnDestination);
    if (ZR_UNLIKELY(function->hasVariableArguments)) {
        SZrFunctionStackAnchor callBaseAnchor;
        SZrFunctionStackAnchor returnAnchor;
        if (argumentsCount < parametersCount || parametersCount >= stackSize) {
            ZrCore_Debug_RunError(state, "Invalid argument count or frame for variadic function");
            return ZR_NULL;
        }
        ZrCore_Function_StackAnchorInit(state, stackPointer, &callBaseAnchor);
        if (returnDestination != ZR_NULL) {
            ZrCore_Function_StackAnchorInit(state, returnDestination, &returnAnchor);
        }
        restRootDepth = state->temporaryRootLength;
        restArray = function_pack_rest_parameters(state, stackPointer, parametersCount, argumentsCount);
        if (restArray == ZR_NULL) {
            ZrCore_Debug_RunError(state, "Could not bind variadic array parameter");
            return ZR_NULL;
        }
        stackPointer = ZrCore_Function_StackAnchorRestore(state, &callBaseAnchor);
        if (returnDestination != ZR_NULL) {
            returnDestination = ZrCore_Function_StackAnchorRestore(state, &returnAnchor);
        }
        argumentsCount = parametersCount;
        state->stackTop.valuePointer = stackPointer + 1u + argumentsCount;
    }
    if (hasArgumentSourceFrameAnchor) {
        argumentSourceFrameBase = ZrCore_Function_StackAnchorRestore(state, &argumentSourceFrameBaseAnchor);
    }
    if (hasReceiverSourceFrameAnchor) {
        receiverSourceFrameBase = ZrCore_Function_StackAnchorRestore(state, &receiverSourceFrameBaseAnchor);
    }
    entryClearStackSize = (TZrSize)(cachedEntryClearStackSizePlusOne - 1u);
    callInfo = previousCallInfo->next;
    if (ZR_UNLIKELY(callInfo == ZR_NULL)) {
        callInfo = ZrCore_CallInfo_Extend(state);
    }
    if (ZR_UNLIKELY(callInfo == ZR_NULL)) {
        if (restArray != ZR_NULL) {
            ZrCore_Gc_TemporaryRootsRestore(state, restRootDepth);
        }
        return ZR_NULL;
    }

    function_init_vm_call_info(state,
                               callInfo,
                               previousCallInfo,
                               stackPointer,
                               stackPointer + 1 + frameStorageSlotCount,
                               resultCount,
                               returnDestination,
                               frameStorageSlotCount,
                               function->instructionsList,
                               function_debug_trap_from_hook_signal(debugHookSignal));
    callInfo->metadataFunction = function;
    if (hasArgumentSourceFrame) {
        ZrCore_Function_SetCallInfoArgumentSourceFrame(callInfo,
                                                       argumentSourceFrameBase,
                                                       argumentSourceStartSlot);
    }
    state->callInfoList = callInfo;
    if (entryClearStackSize > argumentsCount) {
        function_initialize_vm_frame_slots(stackPointer, argumentsCount, entryClearStackSize);
    }
    function_initialize_vm_frame_storage_padding(stackPointer, stackSize, frameStorageSlotCount);
    function_call_info_stack_anchors_init(state, callInfo, &callInfoAnchors);
    function_copy_value_frame_parameters_from_call_window(state,
                                                          function,
                                                          stackPointer,
                                                          stackPointer,
                                                          argumentsCount,
                                                          callInfo);
    function_call_info_stack_anchors_restore_and_reanchor(state, callInfo, &callInfoAnchors, &stackPointer);
    ZrCore_Function_InitializeFrameLayoutStorage(state, stackPointer, function, argumentsCount);
    function_call_info_stack_anchors_restore_and_reanchor(state, callInfo, &callInfoAnchors, &stackPointer);
    if (restArray != ZR_NULL) {
        function_bind_rest_parameter(state, function, stackPointer + 1u, restArray);
        state->stackTop.valuePointer = stackPointer + 2u + parametersCount;
        ZrCore_Gc_TemporaryRootsRestore(state, restRootDepth);
    }
    if (!function_prepare_inline_frame_parameters(
                    state,
                    function,
                    stackPointer,
                    callInfo,
                    hasReceiverSourceFrame,
                    receiverSourceFrameBase,
                    receiverSourceSlot)) {
        function_call_info_stack_anchors_restore_and_reanchor(
                state, callInfo, &callInfoAnchors, &stackPointer);
        (void)ZrCore_Function_DropInlineFrameValues(
                state,
                function,
                stackPointer + 1,
                ZrCore_Function_ResolvePrototypeFrameTypeLayout,
                state);
        function_call_info_stack_anchors_restore(state, callInfo, &callInfoAnchors);
        state->callInfoList = previousCallInfo;
        ZrCore_Debug_RunError(state, "FUNCTION_PRECALL: failed to bind inline receiver/parameters for '%s'",
                             function->functionName != ZR_NULL
                                     ? ZrCore_String_GetNativeString(function->functionName) : "<anonymous>");
        return ZR_NULL;
    }
    function_call_info_stack_anchors_restore_and_reanchor(state, callInfo, &callInfoAnchors, &stackPointer);
    if (parametersCount != argumentsCount) {
        state->stackTop.valuePointer = stackPointer + 1 + parametersCount;
    }
    if (ZR_UNLIKELY(debugHookSignal & ZR_DEBUG_HOOK_MASK_CALL)) {
        ZrCore_Debug_Hook(state,
                          ZR_DEBUG_HOOK_EVENT_CALL,
                          ZR_RUNTIME_DEBUG_HOOK_LINE_NONE,
                          1,
                          (TZrUInt32)argumentsCount);
        function_call_info_stack_anchors_restore_and_reanchor(state, callInfo, &callInfoAnchors, &stackPointer);
    }
    function_call_info_stack_anchors_restore(state, callInfo, &callInfoAnchors);
    ZR_ASSERT(callInfo->functionTop.valuePointer <= state->stackTail.valuePointer);
    return callInfo;
}

SZrCallInfo *ZrCore_Function_PreCallKnownValue(struct SZrState *state,
                                           TZrStackValuePointer stackPointer,
                                           SZrTypeValue *callableValue,
                                          TZrSize resultCount,
                                          TZrStackValuePointer returnDestination) {
    return function_pre_call_dispatch(state, stackPointer, callableValue, resultCount, returnDestination);
}

SZrCallInfo *ZrCore_Function_PreCallKnownVmValue(struct SZrState *state,
                                            TZrStackValuePointer stackPointer,
                                            SZrTypeValue *callableValue,
                                            TZrSize resultCount,
                                            TZrStackValuePointer returnDestination) {
    SZrFunction *function = ZR_NULL;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(callableValue != ZR_NULL);

    /*
     * KNOWN_VM_CALL already proves the callee family, so zero-capture VM
     * functions do not need to be re-materialized as closures on every hot
     * dispatch. Keeping the base slot as FUNCTION trims the steady-state path
     * while still preserving closure materialization for capturing functions.
     */
    if (callableValue->type == ZR_VALUE_TYPE_FUNCTION && !callableValue->isNative) {
        function = function_refresh_forwarded_vm_function_value(state, callableValue);
        if (function != ZR_NULL && function->closureValueLength == 0) {
            return function_pre_call_vm(state, stackPointer, resultCount, returnDestination, function);
        }
    }

    {
        SZrFunctionStackAnchor stackPointerAnchor;

        ZrCore_Function_StackAnchorInit(state, stackPointer, &stackPointerAnchor);
        if (!function_prepare_vm_callable_value(state, stackPointer, &callableValue, &function)) {
            return ZR_NULL;
        }
        stackPointer = ZrCore_Function_StackAnchorRestore(state, &stackPointerAnchor);
    }

    ZR_ASSERT(function != ZR_NULL);
    return function_pre_call_vm(state, stackPointer, resultCount, returnDestination, function);
}

SZrCallInfo *ZrCore_Function_PreCallKnownVmValueWithArgumentSource(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        SZrTypeValue *callableValue,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination,
        TZrStackValuePointer argumentSourceFrameBase,
        TZrUInt32 argumentSourceStartSlot) {
    SZrFunction *function = ZR_NULL;
    SZrFunctionStackAnchor stackPointerAnchor;
    SZrFunctionStackAnchor argumentSourceFrameBaseAnchor;
    TZrSize argumentsCount;
    TZrBool hasArgumentSourceFrame = argumentSourceFrameBase != ZR_NULL;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(callableValue != ZR_NULL);

    argumentsCount = ZR_CAST_INT64(state->stackTop.valuePointer - stackPointer) - 1;
    if (callableValue->type == ZR_VALUE_TYPE_FUNCTION && !callableValue->isNative) {
        function = function_refresh_forwarded_vm_function_value(state, callableValue);
        if (function != ZR_NULL && function->closureValueLength == 0) {
            return function_pre_call_resolved_vm_internal(state,
                                                          stackPointer,
                                                          function,
                                                          argumentsCount,
                                                          resultCount,
                                                          returnDestination,
                                                          ZR_FALSE,
                                                          argumentSourceFrameBase,
                                                          argumentSourceStartSlot,
                                                          hasArgumentSourceFrame,
                                                          ZR_NULL,
                                                          0u,
                                                          ZR_FALSE);
        }
    }

    ZrCore_Function_StackAnchorInit(state, stackPointer, &stackPointerAnchor);
    if (hasArgumentSourceFrame) {
        ZrCore_Function_StackAnchorInit(state, argumentSourceFrameBase, &argumentSourceFrameBaseAnchor);
    }
    if (!function_prepare_vm_callable_value(state, stackPointer, &callableValue, &function)) {
        return ZR_NULL;
    }
    stackPointer = ZrCore_Function_StackAnchorRestore(state, &stackPointerAnchor);
    if (hasArgumentSourceFrame) {
        argumentSourceFrameBase = ZrCore_Function_StackAnchorRestore(state, &argumentSourceFrameBaseAnchor);
    }

    ZR_ASSERT(function != ZR_NULL);
    return function_pre_call_resolved_vm_internal(state,
                                                  stackPointer,
                                                  function,
                                                  argumentsCount,
                                                  resultCount,
                                                  returnDestination,
                                                  ZR_FALSE,
                                                  argumentSourceFrameBase,
                                                  argumentSourceStartSlot,
                                                  hasArgumentSourceFrame,
                                                  ZR_NULL,
                                                  0u,
                                                  ZR_FALSE);
}

SZrCallInfo *ZrCore_Function_PreCallKnownVmValueWithReceiverSource(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        SZrTypeValue *callableValue,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination,
        TZrStackValuePointer receiverSourceFrameBase,
        TZrUInt32 receiverSourceSlot) {
    SZrFunction *function = ZR_NULL;
    SZrFunctionStackAnchor stackPointerAnchor;
    SZrFunctionStackAnchor receiverSourceFrameBaseAnchor;
    TZrSize argumentsCount;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(callableValue != ZR_NULL);
    ZR_ASSERT(receiverSourceFrameBase != ZR_NULL);

    argumentsCount = ZR_CAST_INT64(state->stackTop.valuePointer - stackPointer) - 1;
    if (callableValue->type == ZR_VALUE_TYPE_FUNCTION && !callableValue->isNative) {
        function = function_refresh_forwarded_vm_function_value(state, callableValue);
        if (function != ZR_NULL && function->closureValueLength == 0) {
            return function_pre_call_resolved_vm_internal(
                    state,
                    stackPointer,
                    function,
                    argumentsCount,
                    resultCount,
                    returnDestination,
                    ZR_FALSE,
                    ZR_NULL,
                    0u,
                    ZR_FALSE,
                    receiverSourceFrameBase,
                    receiverSourceSlot,
                    ZR_TRUE);
        }
    }

    ZrCore_Function_StackAnchorInit(state, stackPointer, &stackPointerAnchor);
    ZrCore_Function_StackAnchorInit(state, receiverSourceFrameBase, &receiverSourceFrameBaseAnchor);
    if (!function_prepare_vm_callable_value(state, stackPointer, &callableValue, &function)) {
        return ZR_NULL;
    }
    stackPointer = ZrCore_Function_StackAnchorRestore(state, &stackPointerAnchor);
    receiverSourceFrameBase = ZrCore_Function_StackAnchorRestore(state, &receiverSourceFrameBaseAnchor);

    ZR_ASSERT(function != ZR_NULL);
    return function_pre_call_resolved_vm_internal(
            state,
            stackPointer,
            function,
            argumentsCount,
            resultCount,
            returnDestination,
            ZR_FALSE,
            ZR_NULL,
            0u,
            ZR_FALSE,
            receiverSourceFrameBase,
            receiverSourceSlot,
            ZR_TRUE);
}

SZrCallInfo *ZrCore_Function_PreCallResolvedVmFunction(struct SZrState *state,
                                                   TZrStackValuePointer stackPointer,
                                                   SZrFunction *function,
                                                   TZrSize argumentsCount,
                                                   TZrSize resultCount,
                                                   TZrStackValuePointer returnDestination) {
    return function_pre_call_resolved_vm(
            state,
            stackPointer,
            function,
            argumentsCount,
            resultCount,
            returnDestination);
}

static ZR_FORCE_INLINE void function_copy_packed_direct_value_frame_parameters_exact_args(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer functionBase,
        TZrSize parameterCount,
        TZrBool argumentsArePlain) {
    SZrProfileRuntime *profileRuntime =
            state->global != ZR_NULL ? state->global->profileRuntime : ZR_NULL;
    TZrBool recordHelpers =
            (TZrBool)(profileRuntime != ZR_NULL && profileRuntime->recordHelpers);
    TZrStackValuePointer frameBase = functionBase + 1u;
    TZrByte *byteValueBase =
            (TZrByte *)frameBase +
            function->stackSize * sizeof(SZrTypeValueOnStack);

    if (parameterCount == 0u) {
        if (ZR_UNLIKELY(recordHelpers)) {
            profileRuntime->helperCounts[
                    ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_COPY_EMPTY]++;
        }
        return;
    }

    if (ZR_LIKELY(argumentsArePlain && !recordHelpers)) {
        /* The packed slots were just cleared, so there is nothing to release. */
        for (TZrSize index = 0u; index < parameterCount; index++) {
            frameBase[function->stackSize + index].value = frameBase[index].value;
        }
        return;
    }

    for (TZrUInt32 index = 0u; index < parameterCount; index++) {
        const SZrTypeValue *sourceValue =
                ZrCore_Stack_GetValue(frameBase + index);
        SZrTypeValue *byteDestination =
                (SZrTypeValue *)(byteValueBase +
                                 index * sizeof(SZrTypeValueOnStack));

        if (ZR_UNLIKELY(recordHelpers)) {
            profileRuntime->helperCounts[
                    ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_LAYOUT_VISIT]++;
            profileRuntime->helperCounts[
                    ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_COPY_DIRECT]++;
        }
        ZrCore_Value_Copy(state, byteDestination, sourceValue);
    }
}

static ZR_FORCE_INLINE SZrCallInfo *function_try_pre_call_prepared_resolved_vm_packed_direct_exact_args(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        struct SZrFunction *function,
        TZrSize argumentsCount,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination,
        TZrBool argumentsArePlain) {
    SZrCallInfo *callInfo;
    SZrCallInfo *previousCallInfo;
    TZrSize entryClearStackSize;
    TZrSize frameStorageSlotCount;
    TZrSize stackSize;

    if (state == ZR_NULL || stackPointer == ZR_NULL || function == ZR_NULL ||
        state->debugHookSignal != 0u || function->hasVariableArguments ||
        function->parameterCount != argumentsCount ||
        !ZrCore_Function_HasDirectValueFrameSlotSummary(function)) {
        return ZR_NULL;
    }

    stackSize = function->stackSize;
    frameStorageSlotCount = ZrCore_Function_GetFrameStorageSlotCount(function);
    if (frameStorageSlotCount <= stackSize ||
        state->stackTop.valuePointer != stackPointer + 1u + argumentsCount ||
        state->stackTail.valuePointer - stackPointer <
                (TZrMemoryOffset)(frameStorageSlotCount + 1u)) {
        return ZR_NULL;
    }

    entryClearStackSize = function_resolve_vm_entry_clear_stack_size(function);
    if (entryClearStackSize > frameStorageSlotCount) {
        return ZR_NULL;
    }
    previousCallInfo = state->callInfoList;
    if (previousCallInfo == ZR_NULL || previousCallInfo->next == ZR_NULL) {
        return ZR_NULL;
    }
    callInfo = previousCallInfo->next;

    function_init_vm_call_info_exact_args_steady_state_inline(
            callInfo,
            previousCallInfo,
            stackPointer,
            stackPointer + 1u + frameStorageSlotCount,
            resultCount,
            returnDestination,
            frameStorageSlotCount,
            function->instructionsList);
    callInfo->metadataFunction = function;
    state->callInfoList = callInfo;
    if (entryClearStackSize == stackSize && argumentsCount <= stackSize) {
        /* The packed copy starts where the slots end, so one run covers both. */
        function_reset_stack_slots_to_null(
                stackPointer + 1u + argumentsCount,
                stackPointer + 1u + frameStorageSlotCount);
    } else {
        if (entryClearStackSize > argumentsCount) {
            function_initialize_vm_frame_slots(
                    stackPointer, argumentsCount, entryClearStackSize);
        }
        function_initialize_vm_frame_storage_padding(
                stackPointer, stackSize, frameStorageSlotCount);
    }
    function_copy_packed_direct_value_frame_parameters_exact_args(
            state, function, stackPointer, argumentsCount, argumentsArePlain);

    ZR_ASSERT(callInfo->functionTop.valuePointer <= state->stackTail.valuePointer);
    return callInfo;
}

SZrCallInfo *function_try_enter_packed_frame(struct SZrState *state,
                                             SZrCallInfo *callInfo,
                                             TZrUInt32 functionSlot,
                                             TZrSize argumentsCount,
                                             TZrStackValuePointer returnDestination) {
    const SZrFunction *caller = callInfo->metadataFunction;
    TZrStackValuePointer callerBase = callInfo->functionBase.valuePointer + 1u;
    TZrStackValuePointer source;
    TZrStackValuePointer functionBase;
    TZrStackValuePointer frameBase;
    TZrUInt32 callerStorageSlotCountPlusOne = ZrCore_CallInfo_GetFrameStorageSlotCountPlusOne(callInfo);
    SZrTypeValue callable;
    SZrFunction *function;
    SZrCallInfo *nextCallInfo = callInfo->next;
    TZrSize frameStorageSlotCount;
    TZrBool ownersMayExist;

    if (state->debugHookSignal != 0u || state->callInfoList != callInfo || nextCallInfo == ZR_NULL ||
        callerStorageSlotCountPlusOne == 0u || !ZrCore_Function_HasDirectValueFrameSlotSummary(caller) ||
        functionSlot >= caller->frameSlotLayoutLength ||
        argumentsCount >= caller->frameSlotLayoutLength - functionSlot) {
        return ZR_NULL;
    }

    source = callerBase + caller->stackSize + functionSlot;
    callable = source->value;
    if (callable.isNative || !function_precall_value_is_plain_reference(&callable)) {
        return ZR_NULL;
    }
    if (callable.type == ZR_VALUE_TYPE_CLOSURE) {
        callable.value.object = function_refresh_forwarded_raw_object(callable.value.object);
        function = ZR_CAST_VM_CLOSURE(state, callable.value.object)->function;
        if (function == ZR_NULL) {
            return ZR_NULL;
        }
        function = (SZrFunction *)function_refresh_forwarded_raw_object(ZR_CAST_RAW_OBJECT_AS_SUPER(function));
    } else if (callable.type == ZR_VALUE_TYPE_FUNCTION) {
        function = function_refresh_forwarded_vm_function_value(state, &callable);
    } else {
        return ZR_NULL;
    }
    if (!ZrCore_Function_HasDirectValueFrameSlotSummary(function) || function->hasVariableArguments ||
        function->parameterCount != argumentsCount ||
        function_resolve_vm_entry_clear_stack_size(function) != function->stackSize) {
        return ZR_NULL;
    }

    /* The new frame starts above everything the caller has reserved. */
    functionBase = callerBase + callerStorageSlotCountPlusOne - 1u;
    if (functionBase < state->stackTop.valuePointer) {
        functionBase = state->stackTop.valuePointer;
    }
    frameBase = functionBase + 1u;
    frameStorageSlotCount = ZrCore_Function_GetFrameStorageSlotCount(function);
    if (frameStorageSlotCount < (TZrSize)function->stackSize + function->frameSlotLayoutLength ||
        argumentsCount > function->stackSize ||
        state->stackTail.valuePointer - functionBase < (TZrMemoryOffset)(frameStorageSlotCount + 1u)) {
        return ZR_NULL;
    }

    /* Nothing reads the slots above the stack top, so a value that stops the loop leaves no trace.
     * An owner in the dense copy of an argument has to be released after the call. */
    ownersMayExist = ownership_owned_value_may_exist();
    for (TZrSize index = 0u; index < argumentsCount; index++) {
        const SZrTypeValue *argument = &source[index + 1u].value;

        if ((!function_precall_value_is_plain_scalar(argument) &&
             !function_precall_value_is_plain_reference(argument)) ||
            (ownersMayExist && callerBase[functionSlot + index + 1u].value.ownershipKind !=
                                       ZR_OWNERSHIP_VALUE_KIND_NONE)) {
            return ZR_NULL;
        }
        frameBase[index].value = *argument;
    }
    functionBase->value = callable;

    function_init_vm_call_info_exact_args_steady_state_inline(
            nextCallInfo,
            callInfo,
            functionBase,
            frameBase + frameStorageSlotCount,
            1u,
            returnDestination,
            frameStorageSlotCount,
            function->instructionsList);
    nextCallInfo->metadataFunction = function;
    /* The packed copy starts where the slots end, so one run covers both. */
    function_reset_stack_slots_to_null(frameBase + argumentsCount, frameBase + frameStorageSlotCount);
    for (TZrSize index = 0u; index < argumentsCount; index++) {
        frameBase[function->stackSize + index].value = frameBase[index].value;
    }
    state->stackTop.valuePointer = frameBase + argumentsCount;
    state->callInfoList = nextCallInfo;

    ZR_ASSERT(nextCallInfo->functionTop.valuePointer <= state->stackTail.valuePointer);
    return nextCallInfo;
}

SZrCallInfo *ZrCore_Function_TryPreCallPlainArguments(struct SZrState *state,
                                                      TZrStackValuePointer stackPointer,
                                                      struct SZrFunction *function,
                                                      TZrSize argumentsCount,
                                                      TZrSize resultCount,
                                                      TZrStackValuePointer returnDestination) {
    return function_try_pre_call_prepared_resolved_vm_packed_direct_exact_args(
            state, stackPointer, function, argumentsCount, resultCount, returnDestination, ZR_TRUE);
}

static ZR_FORCE_INLINE TZrBool function_stack_slots_have_owner(TZrStackValuePointer slot, TZrStackValuePointer end) {
    TZrUInt32 kinds = (TZrUInt32)ZR_OWNERSHIP_VALUE_KIND_NONE;

    for (; slot < end; slot++) {
        kinds |= (TZrUInt32)slot->value.ownershipKind;
    }
    return (TZrBool)(kinds != (TZrUInt32)ZR_OWNERSHIP_VALUE_KIND_NONE);
}

TZrBool function_try_reuse_packed_tail_frame(struct SZrState *state,
                                             SZrCallInfo *callInfo,
                                             TZrUInt32 functionSlot,
                                             TZrSize argumentsCount) {
    const SZrFunction *previousFunction = callInfo->metadataFunction;
    TZrStackValuePointer functionBase = callInfo->functionBase.valuePointer;
    TZrStackValuePointer frameBase = functionBase + 1u;
    TZrStackValuePointer source;
    TZrStackValuePointer frameTop;
    TZrStackValuePointer returnDestination;
    SZrTypeValue callable;
    SZrFunction *function;
    TZrSize frameStorageSlotCount;

    if (state->debugHookSignal != 0u || state->callInfoList != callInfo ||
        !ZrCore_Function_HasDirectValueFrameSlotSummary(previousFunction) ||
        functionSlot >= previousFunction->frameSlotLayoutLength ||
        argumentsCount >= previousFunction->frameSlotLayoutLength - functionSlot) {
        return ZR_FALSE;
    }

    source = frameBase + previousFunction->stackSize + functionSlot;
    callable = source->value;
    if (callable.isNative || !function_precall_value_is_plain_reference(&callable)) {
        return ZR_FALSE;
    }
    if (callable.type == ZR_VALUE_TYPE_CLOSURE) {
        function = function_try_get_vm_closure_function(state, &callable);
    } else if (callable.type == ZR_VALUE_TYPE_FUNCTION) {
        function = function_try_prepare_cached_stateless_function_value(state, &callable);
    } else {
        return ZR_FALSE;
    }
    if (!ZrCore_Function_HasDirectValueFrameSlotSummary(function) || function->hasVariableArguments ||
        function->parameterCount != argumentsCount) {
        return ZR_FALSE;
    }
    frameStorageSlotCount = ZrCore_Function_GetFrameStorageSlotCount(function);
    if (frameStorageSlotCount < (TZrSize)function->stackSize + function->frameSlotLayoutLength ||
        state->stackTail.valuePointer - frameBase < (TZrMemoryOffset)frameStorageSlotCount) {
        return ZR_FALSE;
    }

    for (TZrSize index = 1u; index <= argumentsCount; index++) {
        if (!function_precall_value_is_plain_scalar(&source[index].value) &&
            !function_precall_value_is_plain_reference(&source[index].value)) {
            return ZR_FALSE;
        }
    }
    /* An owner anywhere in the old frame needs the checked release. */
    ZR_ASSERT(ownership_owned_value_may_exist() ||
              !function_stack_slots_have_owner(frameBase, callInfo->functionTop.valuePointer));
    if (ownership_owned_value_may_exist() &&
        function_stack_slots_have_owner(frameBase, callInfo->functionTop.valuePointer)) {
        return ZR_FALSE;
    }

    /* The source lies above every destination, so an ascending copy reads each argument in time. */
    functionBase->value = callable;
    for (TZrSize index = 0u; index < argumentsCount; index++) {
        frameBase[index].value = source[index + 1u].value;
    }
    frameTop = frameBase + frameStorageSlotCount;
    function_reset_stack_slots_to_null(
            frameBase + argumentsCount,
            frameTop > callInfo->functionTop.valuePointer ? frameTop : callInfo->functionTop.valuePointer);
    for (TZrSize index = 0u; index < argumentsCount; index++) {
        frameBase[function->stackSize + index].value = frameBase[index].value;
    }

    returnDestination = callInfo->hasReturnDestination ? callInfo->returnDestination : functionBase;
    callInfo->functionTop.valuePointer = frameTop;
    function_assign_debug_frame_generation(state, callInfo);
    function_reinitialize_vm_call_info_runtime_state(
            callInfo, callInfo->callStatus, returnDestination, function->instructionsList, ZR_DEBUG_SIGNAL_NONE);
    function_set_call_info_frame_storage_slot_count(callInfo, frameStorageSlotCount);
    callInfo->metadataFunction = function;
    state->stackTop.valuePointer = frameBase + argumentsCount;
    return ZR_TRUE;
}

SZrCallInfo *ZrCore_Function_PreCallPreparedResolvedVmFunction(struct SZrState *state,
                                                               TZrStackValuePointer stackPointer,
                                                               SZrFunction *function,
                                                               TZrSize argumentsCount,
                                                               TZrSize resultCount,
                                                               TZrStackValuePointer returnDestination) {
    SZrCallInfo *callInfo;

    if (ZrCore_Function_HasDirectValueFrameSlotSummary(function)) {
        callInfo = function_try_pre_call_prepared_resolved_vm_packed_direct_exact_args(
                state,
                stackPointer,
                function,
                argumentsCount,
                resultCount,
                returnDestination,
                ZR_FALSE);
        if (ZR_LIKELY(callInfo != ZR_NULL)) {
            return callInfo;
        }
    }

    callInfo = function_try_pre_call_prepared_resolved_vm_exact_args_steady_state_inline(
            state,
            stackPointer,
            function,
            argumentsCount,
            resultCount,
            returnDestination);
    if (ZR_LIKELY(callInfo != ZR_NULL)) {
        return callInfo;
    }

    return function_pre_call_resolved_vm_internal(
            state,
            stackPointer,
            function,
            argumentsCount,
            resultCount,
            returnDestination,
            ZR_TRUE,
            ZR_NULL,
            0u,
            ZR_FALSE,
            ZR_NULL,
            0u,
            ZR_FALSE);
}

SZrCallInfo *ZrCore_Function_PreCallPreparedResolvedVmFunctionWithArgumentSource(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        struct SZrFunction *function,
        TZrSize argumentsCount,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination,
        TZrStackValuePointer argumentSourceFrameBase,
        TZrUInt32 argumentSourceStartSlot) {
    SZrCallInfo *caller = state->callInfoList;
    SZrFunction *callerFunction = caller != ZR_NULL ? caller->metadataFunction : ZR_NULL;
    /* The interpreter already staged these arguments in a fresh dense window.
     * They require no source-place transaction, ownership transfer or inline
     * binding. Reuse the exact-argument entry path instead of staging twice. */
    if (caller != ZR_NULL && caller->functionBase.valuePointer != ZR_NULL &&
        argumentSourceFrameBase == caller->functionBase.valuePointer + 1u &&
        ZrCore_Function_HasDirectValueFrameSlotSummary(callerFunction) &&
        ZrCore_Function_HasDirectValueFrameSlotSummary(function) &&
        argumentSourceStartSlot <= callerFunction->frameSlotLayoutLength &&
        argumentsCount <= callerFunction->frameSlotLayoutLength - argumentSourceStartSlot) {
        TZrStackValuePointer source = argumentSourceFrameBase + callerFunction->stackSize +
                                     argumentSourceStartSlot;
        TZrSize index = 0u;
        TZrBool argumentsArePlain = ZR_TRUE;
        for (; index < argumentsCount; ++index) {
            const SZrTypeValue *argument = &source[index].value;

            if (!function_precall_values_are_identical(argument, &stackPointer[1u + index].value)) break;
            if (function_precall_value_is_plain_scalar(argument)) continue;
            /* The checked path also releases an owner left in the dense slot. */
            if (function_precall_value_is_plain_reference(argument) &&
                argumentSourceFrameBase[argumentSourceStartSlot + index].value.ownershipKind ==
                        ZR_OWNERSHIP_VALUE_KIND_NONE) continue;
            /* A receiver can also be a struct object, which copying may clone. */
            if (index != 0u || argument->type != ZR_VALUE_TYPE_OBJECT || !argument->isGarbageCollectable ||
                argument->isNative || argument->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||
                argument->ownershipControl != ZR_NULL || argument->ownershipWeakRef != ZR_NULL) break;
            argumentsArePlain = ZR_FALSE;
        }
        if (index == argumentsCount) {
            SZrCallInfo *prepared = function_try_pre_call_prepared_resolved_vm_packed_direct_exact_args(
                    state, stackPointer, function, argumentsCount, resultCount, returnDestination, argumentsArePlain);
            if (prepared != ZR_NULL) return prepared;
        }
    }
    return function_pre_call_resolved_vm_internal(
            state,
            stackPointer,
            function,
            argumentsCount,
            resultCount,
            returnDestination,
            ZR_TRUE,
            argumentSourceFrameBase,
            argumentSourceStartSlot,
            argumentSourceFrameBase != ZR_NULL,
            ZR_NULL,
            0u,
            ZR_FALSE);
}

SZrCallInfo *ZrCore_Function_TryPreCallPreparedResolvedVmFunctionExactArgsSteadyState(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        struct SZrFunction *function,
        TZrSize argumentsCount,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination) {
    if (state == ZR_NULL || stackPointer == ZR_NULL || function == ZR_NULL) {
        return ZR_NULL;
    }

    return function_try_pre_call_prepared_resolved_vm_exact_args_steady_state_inline(
            state,
            stackPointer,
            function,
            argumentsCount,
            resultCount,
            returnDestination);
}

SZrCallInfo *ZrCore_Function_PreCallResolvedNativeFunction(struct SZrState *state,
                                                      TZrStackValuePointer stackPointer,
                                                      FZrNativeFunction nativeFunction,
                                                      TZrSize resultCount,
                                                      TZrStackValuePointer returnDestination) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(nativeFunction != ZR_NULL);

    function_pre_call_native(state, stackPointer, resultCount, nativeFunction, returnDestination);
    return ZR_NULL;
}

TZrSize ZrCore_Function_CallPreparedResolvedNativeFunctionSingleResultFast(struct SZrState *state,
                                                                           TZrStackValuePointer stackPointer,
                                                                           TZrStackValuePointer preparedFunctionTop,
                                                                           FZrNativeFunction nativeFunction,
                                                                           TZrStackValuePointer returnDestination) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(preparedFunctionTop != ZR_NULL);
    ZR_ASSERT(nativeFunction != ZR_NULL);
    ZR_ASSERT(function_can_use_resolved_native_single_result_fast_path(state->debugHookSignal, 1u, returnDestination));

    return function_call_resolved_native_prepared_frame_single_result_fast(state,
                                                                           stackPointer,
                                                                           preparedFunctionTop,
                                                                           nativeFunction,
                                                                           returnDestination);
}

TZrBool ZrCore_Function_CallPreparedResolvedNativeFunctionSingleResultFastRestore(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        TZrStackValuePointer preparedFunctionTop,
        FZrNativeFunction nativeFunction,
        TZrMemoryOffset savedStackTopOffset,
        SZrCallInfo *savedCallInfo,
        TZrMemoryOffset originalCallInfoTopOffset,
        TZrBool hasOriginalCallInfoTopAnchor,
        SZrTypeValue *result,
        TZrMemoryOffset resultOffset,
        TZrBool hasResultAnchor) {
    TZrSize returnCount = 0;
    SZrCallInfo stackLocalCallInfo;
    SZrCallInfo *callInfo = &stackLocalCallInfo;
    SZrCallInfo *previousCallInfo;
    TZrStackValuePointer savedStackTop;
    TZrStackValuePointer returnSource = ZR_NULL;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(preparedFunctionTop != ZR_NULL);
    ZR_ASSERT(nativeFunction != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);
    ZR_ASSERT(function_can_use_resolved_native_single_result_fast_path(state->debugHookSignal, 1u, ZR_NULL));
    ZR_ASSERT(state->callInfoList != ZR_NULL);

    previousCallInfo = state->callInfoList;
    function_init_stack_local_native_call_info(state,
                                               callInfo,
                                               previousCallInfo,
                                               stackPointer,
                                               preparedFunctionTop);
    state->callInfoList = callInfo;
    ZR_ASSERT(callInfo->functionTop.valuePointer <= state->stackTail.valuePointer);

    ZR_THREAD_UNLOCK(state);
    returnCount = (state->executionBudget == ZR_NULL || ZrCore_ExecutionBudget_NativeEnter(state, ZR_FALSE))
                          ? nativeFunction(state) : 0;
    ZR_THREAD_LOCK(state);
    if (ZR_UNLIKELY(state->executionBudget != ZR_NULL)) {
        state->executionBudget->countedNativeFrame = ZR_NULL;
        (void)ZrCore_ExecutionBudget_Poll(state, ZR_FALSE);
    }

    if ((state->threadStatus == ZR_THREAD_STATUS_FINE ||
         state->threadStatus == ZR_THREAD_STATUS_EXECUTION_TERMINATED) &&
        function_native_frame_has_pending_close_work(state, callInfo)) {
        TZrStackValuePointer returnTop = state->stackTop.valuePointer;
        if (state->stackTop.valuePointer < callInfo->functionTop.valuePointer) {
            state->stackTop.valuePointer = callInfo->functionTop.valuePointer;
        }
        ZrCore_Closure_CloseClosure(state,
                                    callInfo->functionBase.valuePointer + 1,
                                    ZR_THREAD_STATUS_INVALID,
                                    ZR_FALSE);
        state->stackTop.valuePointer = returnTop;
    }

    ZR_STACK_CHECK_CALL_INFO_STACK_COUNT(state, returnCount);
    if (ZR_LIKELY(callInfo->callStatus == ZR_CALL_STATUS_NATIVE_CALL &&
                  callInfo->functionBase.valuePointer != ZR_NULL)) {
        if (returnCount > 0) {
            returnSource = state->stackTop.valuePointer - returnCount;
        }
        function_drop_call_info_inline_frame_values_if_available(state, callInfo);
        state->callInfoList = callInfo->previous;
    } else {
        ZrCore_Function_PostCall(state, callInfo, returnCount);
        if (returnCount > 0 && callInfo->functionBase.valuePointer != ZR_NULL) {
            returnSource = callInfo->functionBase.valuePointer;
        }
    }
    function_restore_stack_local_call_info_next_link(callInfo);

    savedStackTop = function_restore_stack_pointer_offset_fast(state, savedStackTopOffset);
    if (savedCallInfo != ZR_NULL && hasOriginalCallInfoTopAnchor) {
        savedCallInfo->functionTop.valuePointer =
                function_restore_stack_pointer_offset_fast(state, originalCallInfoTopOffset);
    }
    if (hasResultAnchor) {
        result = ZrCore_Stack_GetValue(function_restore_stack_pointer_offset_fast(state, resultOffset));
    }

    if (state->threadStatus == ZR_THREAD_STATUS_FINE && returnSource != ZR_NULL) {
        SZrTypeValue *sourceValue = ZrCore_Stack_GetValue(returnSource);
        if (sourceValue != result) {
            ZrCore_Value_Copy(state, result, sourceValue);
        }
    }

    state->stackTop.valuePointer = savedStackTop;
    state->callInfoList = savedCallInfo;
    return state->threadStatus == ZR_THREAD_STATUS_FINE;
}

TZrSize ZrCore_Function_CallPreparedResolvedNativeFunction(struct SZrState *state,
                                                           TZrStackValuePointer stackPointer,
                                                           TZrStackValuePointer preparedFunctionTop,
                                                           FZrNativeFunction nativeFunction,
                                                           TZrSize resultCount,
                                                           TZrStackValuePointer returnDestination) {
    TZrUInt32 debugHookSignal;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(preparedFunctionTop != ZR_NULL);
    ZR_ASSERT(nativeFunction != ZR_NULL);

    debugHookSignal = state->debugHookSignal;
    if (ZR_LIKELY(function_can_use_resolved_native_single_result_fast_path(debugHookSignal,
                                                                           resultCount,
                                                                           returnDestination))) {
        return ZrCore_Function_CallPreparedResolvedNativeFunctionSingleResultFast(state,
                                                                                  stackPointer,
                                                                                  preparedFunctionTop,
                                                                                  nativeFunction,
                                                                                  returnDestination);
    }

    return function_call_resolved_native_prepared_frame(state,
                                                        stackPointer,
                                                        preparedFunctionTop,
                                                        resultCount,
                                                        nativeFunction,
                                                        returnDestination);
}

SZrCallInfo *ZrCore_Function_PreCallKnownNativeValue(struct SZrState *state,
                                                 TZrStackValuePointer stackPointer,
                                                 SZrTypeValue *callableValue,
                                                 TZrSize resultCount,
                                                 TZrStackValuePointer returnDestination) {
    FZrNativeFunction nativeFunction = ZR_NULL;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(callableValue != ZR_NULL);

    switch (callableValue->type) {
        case ZR_VALUE_TYPE_FUNCTION:
        case ZR_VALUE_TYPE_CLOSURE: {
            SZrClosureNative *nativeClosure;

            ZR_ASSERT(callableValue->isNative);
            nativeClosure = ZR_CAST_NATIVE_CLOSURE(state, callableValue->value.object);
            ZR_ASSERT(nativeClosure != ZR_NULL);
            nativeFunction = nativeClosure->nativeFunction;
        } break;
        case ZR_VALUE_TYPE_NATIVE_POINTER:
            nativeFunction = ZR_CAST_FUNCTION_POINTER(callableValue);
            break;
        default:
            ZR_ASSERT(ZR_FALSE && "known native call requires native callable");
            return ZR_NULL;
    }

    ZR_ASSERT(nativeFunction != ZR_NULL);
    return ZrCore_Function_PreCallResolvedNativeFunction(
            state,
            stackPointer,
            nativeFunction,
            resultCount,
            returnDestination);
}

SZrCallInfo *ZrCore_Function_PreCallKnownNativeValueWithArgumentSource(struct SZrState *state,
                                                 TZrStackValuePointer stackPointer,
                                                 SZrTypeValue *callableValue,
                                                 TZrSize resultCount,
                                                 TZrStackValuePointer returnDestination,
                                                 TZrStackValuePointer argumentSourceFrameBase,
                                                 TZrUInt32 argumentSourceStartSlot) {
    FZrNativeFunction nativeFunction = ZR_NULL;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(callableValue != ZR_NULL);

    switch (callableValue->type) {
        case ZR_VALUE_TYPE_FUNCTION:
        case ZR_VALUE_TYPE_CLOSURE: {
            SZrClosureNative *nativeClosure;

            ZR_ASSERT(callableValue->isNative);
            nativeClosure = ZR_CAST_NATIVE_CLOSURE(state, callableValue->value.object);
            ZR_ASSERT(nativeClosure != ZR_NULL);
            nativeFunction = nativeClosure->nativeFunction;
        } break;
        case ZR_VALUE_TYPE_NATIVE_POINTER:
            nativeFunction = ZR_CAST_FUNCTION_POINTER(callableValue);
            break;
        default:
            ZR_ASSERT(ZR_FALSE && "known native call requires native callable");
            return ZR_NULL;
    }

    ZR_ASSERT(nativeFunction != ZR_NULL);
    SZrFunctionStackAnchor sourceAnchor;
    ZrCore_Function_StackAnchorInit(state, argumentSourceFrameBase, &sourceAnchor);
    function_restore_call_pointers_after_stack_check(state, ZR_STACK_NATIVE_CALL_RESERVED_MIN,
            state->stackTop.valuePointer, &stackPointer, &returnDestination);
    argumentSourceFrameBase = ZrCore_Function_StackAnchorRestore(state, &sourceAnchor);
    TZrStackValuePointer preparedTop = state->stackTop.valuePointer + ZR_STACK_NATIVE_CALL_RESERVED_MIN;
    function_reset_stack_slots_to_null(state->stackTop.valuePointer, preparedTop);
    function_call_resolved_native_prepared_frame_with_argument_source(
            state, stackPointer, preparedTop, resultCount, nativeFunction,
            returnDestination, argumentSourceFrameBase, argumentSourceStartSlot);
    return ZR_NULL;
}

SZrCallInfo *ZrCore_Function_PreCall(struct SZrState *state, TZrStackValuePointer stackPointer, TZrSize resultCount,
                                TZrStackValuePointer returnDestination) {
    SZrProfileRuntime *profileRuntime =
            (state != ZR_NULL && state->global != ZR_NULL) ? state->global->profileRuntime : ZR_NULL;

    if (ZR_UNLIKELY(profileRuntime != ZR_NULL && profileRuntime->recordHelpers)) {
        profileRuntime->helperCounts[ZR_PROFILE_HELPER_PRECALL]++;
    }
    return ZrCore_Function_PreCallKnownValue(
            state,
            stackPointer,
            ZrCore_Stack_GetValue(stackPointer),
            resultCount,
            returnDestination);
}

static ZR_FORCE_INLINE void function_move_returns(SZrState *state,
                                                  SZrCallInfo *callInfo,
                                                  TZrStackValuePointer stackPointer,
                                                  TZrSize returnCount, TZrSize expectedReturnCount) {
    switch (expectedReturnCount) {
        case 0: {
            state->stackTop.valuePointer = stackPointer;
            return;
        } break;
        case 1: {
            if (returnCount == 0) {
                SZrTypeValue *destinationFrameValue =
                        function_get_frame_return_destination_value(state, callInfo, stackPointer);
                SZrTypeValue *stackDestinationValue = ZrCore_Stack_GetValue(stackPointer);
                TZrBool frameOverlapsStack =
                        (TZrBool)(destinationFrameValue != ZR_NULL &&
                                  destinationFrameValue != stackDestinationValue &&
                                  ZrCore_Value_SlotsOverlapNoProfile(destinationFrameValue,
                                                                     stackDestinationValue));
                if (frameOverlapsStack) {
                    ZrCore_Value_ResetAsNull(destinationFrameValue);
                } else {
                    ZrCore_Value_ResetAsNull(stackDestinationValue);
                    if (destinationFrameValue != ZR_NULL &&
                        destinationFrameValue != stackDestinationValue) {
                        ZrCore_Value_ResetAsNull(destinationFrameValue);
                    }
                }
            } else {
                TZrStackValuePointer returnSource = state->stackTop.valuePointer - returnCount;
                if (!ZrCore_Function_TryCopyInlineFrameReturnValue(state,
                                                                   callInfo,
                                                                   returnSource,
                                                                   stackPointer,
                                                                   ZrCore_Function_ResolvePrototypeFrameTypeLayout,
                                                                   state)) {
                    SZrTypeValue materializedValue;
                    TZrSize rootDepth = state->temporaryRootLength;
                    const SZrTypeValue *returnSourceValue = function_get_frame_return_source_value(
                            state, callInfo, returnSource, stackPointer, &materializedValue);
                    TZrBool copiedObjectInline = ZrCore_Function_TryCopyObjectReturnValueToInlineDestination(
                            state, callInfo, stackPointer, returnSourceValue);
                    SZrTypeValue *destinationFrameValue =
                            function_get_frame_return_destination_value(state, callInfo, stackPointer);
                    SZrTypeValue *stackDestinationValue = ZrCore_Stack_GetValue(stackPointer);
                    TZrBool frameOverlapsStack =
                            (TZrBool)(destinationFrameValue != ZR_NULL &&
                                      destinationFrameValue != stackDestinationValue &&
                                      ZrCore_Value_SlotsOverlapNoProfile(destinationFrameValue,
                                                                         stackDestinationValue));
                    if (!copiedObjectInline && destinationFrameValue != ZR_NULL) {
                        function_copy_value_slot_allowing_overlap_no_profile(
                                state, destinationFrameValue, returnSourceValue);
                    }
                    if (!frameOverlapsStack) {
                        ZrCore_Stack_CopyValue(state, stackPointer, returnSourceValue);
                        if (!copiedObjectInline && destinationFrameValue != ZR_NULL &&
                            destinationFrameValue != stackDestinationValue &&
                            ZrCore_Value_ShouldTransferMaterializedStackOwnership(stackDestinationValue)) {
                            ZrCore_Ownership_ReleaseValue(state, stackDestinationValue);
                        }
                    }
                    ZrCore_Gc_TemporaryRootsRestore(state, rootDepth);
                }
            }
            state->stackTop.valuePointer = stackPointer + 1;
            return;
        } break;
        default: {
            // todo: if expected more than 1 results
        } break;
    }
    TZrStackValuePointer first = state->stackTop.valuePointer - returnCount;
    if (returnCount > expectedReturnCount) {
        returnCount = expectedReturnCount;
    }
    for (TZrSize i = 0; i < returnCount; i++) {
        if (!ZrCore_Function_TryCopyInlineFrameReturnValue(
                    state, callInfo, first + i, stackPointer + i,
                    ZrCore_Function_ResolvePrototypeFrameTypeLayout, state)) {
            SZrTypeValue materializedValue;
            TZrSize rootDepth = state->temporaryRootLength;
            ZrCore_Stack_CopyValue(state, stackPointer + i,
                    function_get_frame_return_source_value(
                            state, callInfo, first + i, stackPointer + i, &materializedValue));
            ZrCore_Gc_TemporaryRootsRestore(state, rootDepth);
        }
    }
    for (TZrSize i = returnCount; i < expectedReturnCount; i++) {
        ZrCore_Value_ResetAsNull(ZrCore_Stack_GetValue(stackPointer + i));
    }
    state->stackTop.valuePointer = stackPointer + expectedReturnCount;
}

static ZR_FORCE_INLINE void function_post_call_single_result_no_debug_fast(
        SZrState *state,
        SZrCallInfo *callInfo,
        TZrSize resultCount) {
    TZrStackValuePointer destination;
    TZrStackValuePointer returnSource = ZR_NULL;
    TZrStackValuePointer previousFrameStorageTop;
    SZrTypeValue *destinationFrameValue;
    SZrTypeValue *stackDestinationValue;
    TZrBool frameOverlapsStack;
    SZrTypeValue materializedValue;
    TZrSize rootDepth = state->temporaryRootLength;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(callInfo != ZR_NULL);
    ZR_ASSERT(state->debugHookSignal == 0u);
    ZR_ASSERT(callInfo->expectedReturnCount == 1u);
    ZR_ASSERT(!(callInfo->callStatus &
                (ZR_CALL_STATUS_DEBUG_HOOK | ZR_CALL_STATUS_HOOK_YIELD | ZR_CALL_STATUS_DECONSTRUCTOR_CALL |
                 ZR_CALL_STATUS_CALL_INFO_TRANSFER | ZR_CALL_STATUS_CLOSE_CALL)));

    destination = callInfo->hasReturnDestination ? callInfo->returnDestination : callInfo->functionBase.valuePointer;
    ZR_ASSERT(destination != ZR_NULL);
    previousFrameStorageTop = ZrCore_Function_GetCallInfoFrameStorageTop(state, callInfo->previous);
    stackDestinationValue = ZrCore_Stack_GetValue(destination);
    destinationFrameValue = function_get_frame_return_destination_value(state, callInfo, destination);
    frameOverlapsStack = (TZrBool)(destinationFrameValue != ZR_NULL &&
                                   destinationFrameValue != stackDestinationValue &&
                                   ZrCore_Value_SlotsOverlapNoProfile(destinationFrameValue, stackDestinationValue));
    if (resultCount > 0u) {
        returnSource = state->stackTop.valuePointer - resultCount;
    }

    (void)ZrCore_Function_TryCopyInlineReceiverParameterBack(state, callInfo);
    ZrCore_Function_TryCopyInlineConstructorReceiverBack(state, callInfo);

    if (returnSource != ZR_NULL &&
        ZrCore_Function_TryCopyInlineFrameReturnValue(state,
                                                      callInfo,
                                                      returnSource,
                                                      destination,
                                                      ZrCore_Function_ResolvePrototypeFrameTypeLayout,
                                                      state)) {
        function_drop_call_info_inline_frame_values_if_available(state, callInfo);
        state->stackTop.valuePointer = previousFrameStorageTop != ZR_NULL &&
                                       previousFrameStorageTop > destination + 1
                                               ? previousFrameStorageTop
                                               : destination + 1;
        state->callInfoList = callInfo->previous;
        return;
    }

    if (returnSource == ZR_NULL) {
        if (frameOverlapsStack && destinationFrameValue != ZR_NULL) {
            ZrCore_Value_ResetAsNull(destinationFrameValue);
        } else {
            ZrCore_Value_ResetAsNull(stackDestinationValue);
        }
    } else if (returnSource != destination) {
        const SZrTypeValue *returnSourceValue =
                function_get_frame_return_source_value(state, callInfo, returnSource, destination, &materializedValue);
        TZrBool copiedObjectInline = ZrCore_Function_TryCopyObjectReturnValueToInlineDestination(
                state, callInfo, destination, returnSourceValue);
        if (copiedObjectInline) {
            if (!frameOverlapsStack) {
                ZrCore_Stack_CopyValue(state,
                                       destination,
                                       returnSourceValue);
            }
        } else if (frameOverlapsStack && destinationFrameValue != ZR_NULL) {
            function_copy_value_slot_allowing_overlap_no_profile(state, destinationFrameValue, returnSourceValue);
        } else {
            ZrCore_Stack_CopyValue(state,
                                   destination,
                                   returnSourceValue);
        }
    }
    function_drop_call_info_inline_frame_values_if_available(state, callInfo);
    if (returnSource == ZR_NULL) {
        if (destinationFrameValue != ZR_NULL &&
            destinationFrameValue != stackDestinationValue &&
            !frameOverlapsStack) {
            ZrCore_Value_ResetAsNull(destinationFrameValue);
        }
    } else {
        if (destinationFrameValue != ZR_NULL &&
            destinationFrameValue != stackDestinationValue &&
            !frameOverlapsStack) {
            ZrCore_Value_AssignMaterializedStackValueNoProfile(
                    state, destinationFrameValue, stackDestinationValue);
        }
    }

    state->stackTop.valuePointer = previousFrameStorageTop != ZR_NULL &&
                                   previousFrameStorageTop > destination + 1
                                           ? previousFrameStorageTop
                                           : destination + 1;
    state->callInfoList = callInfo->previous;
    ZrCore_Gc_TemporaryRootsRestore(state, rootDepth);
}
/* One plain result for a frame that holds only value slots, from another such frame or from a native function.
 * Nothing can be inline, owned or cloned, so the result goes straight to the caller's dense slot and to its
 * frame slot, as function_move_returns does. */
static ZR_FORCE_INLINE TZrBool function_try_post_call_plain_result(SZrState *state,
                                                                   SZrCallInfo *callInfo,
                                                                   TZrStackValuePointer destination,
                                                                   TZrSize resultCount) {
    SZrCallInfo *caller = callInfo->previous;
    TZrStackValuePointer source = state->stackTop.valuePointer - resultCount;
    TZrStackValuePointer callerBase;
    SZrFunction *callee;
    SZrFunction *callerFunction;
    const SZrTypeValue *value;
    SZrTypeValue *frameValue = ZR_NULL;

    if (resultCount != 1u || callInfo->expectedReturnCount != 1u || caller == ZR_NULL ||
        caller->functionBase.valuePointer == ZR_NULL) {
        return ZR_FALSE;
    }
    callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, caller);
    if (!ZrCore_Function_HasDirectValueFrameSlotSummary(callerFunction)) {
        return ZR_FALSE;
    }
    /* A callee without a function has only dense slots, so its result is read where it was left. */
    callee = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo);
    if (callee != ZR_NULL && (source != callInfo->functionBase.valuePointer ||
                              !ZrCore_Function_HasDirectValueFrameSlotSummary(callee))) {
        return ZR_FALSE;
    }
    callerBase = caller->functionBase.valuePointer + 1;
    if (destination < callerBase || destination >= callerBase + callerFunction->frameSlotLayoutLength ||
        callerFunction->frameSlotLayoutLength > callerFunction->stackSize) {
        return ZR_FALSE;
    }
    value = ZrCore_Stack_GetValueNoProfile(source);
    if (!(function_precall_value_is_plain_scalar(value) || function_precall_value_is_plain_reference(value)) ||
        ZrCore_Stack_GetValueNoProfile(destination)->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE) {
        return ZR_FALSE;
    }
    if (ZR_CALL_INFO_IS_VM(caller)) {
        frameValue = ZrCore_Stack_GetValueNoProfile(destination + callerFunction->stackSize);
        if (frameValue->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE) return ZR_FALSE;
        *frameValue = *value;
    }
    *ZrCore_Stack_GetValueNoProfile(destination) = *value;
    state->stackTop.valuePointer = destination + 1;
    /* A callee with value slots only has nothing to drop but owners. */
    ZR_ASSERT(callee == ZR_NULL || ownership_owned_value_may_exist() ||
              !function_stack_slots_have_owner(callInfo->functionBase.valuePointer + 1,
                                               callInfo->functionBase.valuePointer + 1 + callee->frameSlotLayoutLength));
    if (ownership_owned_value_may_exist()) {
        function_drop_inline_frame_values_for_function_if_available(
                state, callee, function_inline_frame_base_from_call_info(callInfo));
    }
    state->callInfoList = caller;
    return ZR_TRUE;
}

TZrBool ZrCore_Function_TryPostCallPlainResult(struct SZrState *state, struct SZrCallInfo *callInfo) {
    return (TZrBool)(state->debugHookSignal == 0u && callInfo->hasReturnDestination &&
                     function_try_post_call_plain_result(state, callInfo, callInfo->returnDestination, 1u));
}

void ZrCore_Function_PostCall(struct SZrState *state, struct SZrCallInfo *callInfo, TZrSize resultCount) {
    TZrSize expectedReturnCount = callInfo->expectedReturnCount;
    SZrFunction *inlineDropFunction;
    TZrStackValuePointer inlineDropFrameBase;

    if (ZR_UNLIKELY(state->debugHookSignal)) {
        ZrCore_Debug_HookReturn(state, callInfo, resultCount);
    }
    // move result
    TZrStackValuePointer dest = (callInfo->hasReturnDestination)
                                    ? callInfo->returnDestination
                                    : callInfo->functionBase.valuePointer;
    if (function_try_post_call_plain_result(state, callInfo, dest, resultCount)) return;
    inlineDropFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo);
    inlineDropFrameBase = function_inline_frame_base_from_call_info(callInfo);
    (void)ZrCore_Function_TryCopyInlineReceiverParameterBack(state, callInfo);
    ZrCore_Function_TryCopyInlineConstructorReceiverBack(state, callInfo);
    function_move_returns(state, callInfo, dest, resultCount, expectedReturnCount);
    function_drop_inline_frame_values_for_function_if_available(state, inlineDropFunction, inlineDropFrameBase);

    ZR_ASSERT(!(callInfo->callStatus &
                (ZR_CALL_STATUS_DEBUG_HOOK | ZR_CALL_STATUS_HOOK_YIELD | ZR_CALL_STATUS_DECONSTRUCTOR_CALL |
                 ZR_CALL_STATUS_CALL_INFO_TRANSFER | ZR_CALL_STATUS_CLOSE_CALL)));

    state->callInfoList = callInfo->previous;
}

void ZrCore_Function_PostCallPreparedSingleResultFast(struct SZrState *state,
                                                      struct SZrCallInfo *callInfo,
                                                      TZrSize resultCount) {
    function_post_call_single_result_no_debug_fast(state, callInfo, resultCount);
}

#include "bytecode/bytecode_verify.h"
#include "function/function_bytecode_internal.h"

static TZrBool function_verify_constant_function(const void *context, TZrSize index) {
    const SZrTypeValue *value = &((const SZrFunction *)context)->constantValueList[index];
    return (TZrBool)((value->type == ZR_VALUE_TYPE_FUNCTION || value->type == ZR_VALUE_TYPE_CLOSURE) &&
            !value->isNative && value->value.object != ZR_NULL &&
            value->value.object->type == ZR_RAW_OBJECT_TYPE_FUNCTION);
}
static TZrSize function_verify_call_arguments(const void *context, TZrSize index) {
    return ((const SZrFunction *)context)->callSiteCaches[index].argumentCount;
}
static TZrBool function_verify_instructions(const SZrFunction *f, TZrBool guarded) {
    SZrBytecodeVerificationView view = {0};
    if (f == ZR_NULL || f->parameterCount > f->stackSize ||
        (f->constantValueLength && !f->constantValueList) ||
        (f->callSiteCacheLength && !f->callSiteCaches) ||
        (f->catchClauseCount && !f->catchClauseList) ||
        (f->exceptionHandlerCount && !f->exceptionHandlerList)) return ZR_FALSE;
    view.allowGuardedFallthrough = guarded;
    view.instructions = f->instructionsList;
    view.instructionsLength = f->instructionsLength;
    view.stackSize = f->stackSize;
    view.constantVariablesLength = f->constantValueLength;
    view.closureVariablesLength = f->closureValueLength;
    view.memberEntriesLength = f->memberEntryLength;
    view.callSiteCacheLength = f->callSiteCacheLength;
    view.prototypesLength = f->prototypeCount;
    view.exceptionHandlerCount = f->exceptionHandlerCount;
    view.arrayInitialLengthAllowed = ZR_TRUE;
    view.arrayInitialLengthLimit = ((TZrSize)512u * 1024u * 1024u) / sizeof(SZrTypeValue);
    view.context = f;
    view.constantIsFunction = function_verify_constant_function;
    view.callArgumentCount = function_verify_call_arguments;
    if (!bytecode_verify_body(&view)) return ZR_FALSE;
    for (TZrSize n = 0; n < f->catchClauseCount; ++n)
        if (f->catchClauseList[n].targetInstructionOffset >= f->instructionsLength) return ZR_FALSE;
    for (TZrSize n = 0; n < f->exceptionHandlerCount; ++n) {
        const SZrFunctionExceptionHandlerInfo *h = &f->exceptionHandlerList[n];
        if (h->protectedStartInstructionOffset >= f->instructionsLength ||
            h->catchClauseStartIndex > f->catchClauseCount ||
            h->catchClauseCount > f->catchClauseCount - h->catchClauseStartIndex ||
            (h->hasFinally && (h->finallyTargetInstructionOffset >= f->instructionsLength ||
                              h->afterFinallyInstructionOffset >= f->instructionsLength))) return ZR_FALSE;
    }
    return ZR_TRUE;
}

TZrBool ZrCore_Function_VerifyInstructions(const SZrFunction *f) {
    return function_verify_instructions(f, ZR_FALSE);
}
TZrBool function_verify_guarded_instructions(const SZrFunction *f) {
    return function_verify_instructions(f, ZR_TRUE);
}

const SZrFunctionCallSiteCacheEntry *ZrCore_Function_FindOptionalReceiverCallSite(
        const SZrFunction *function, TZrUInt32 instructionIndex) {
    if (function == ZR_NULL || function->callSiteCaches == ZR_NULL) return ZR_NULL;
    for (TZrUInt32 i = 0; i < function->callSiteCacheLength; ++i) {
        const SZrFunctionCallSiteCacheEntry *entry = &function->callSiteCaches[i];
        if (entry->instructionIndex == instructionIndex &&
            ZR_FUNCTION_CALLSITE_CACHE_HAS_OPTIONAL_RECEIVER(entry->kind)) return entry;
    }
    return ZR_NULL;
}

TZrStackValuePointer ZrCore_Function_PrepareOptionalReceiverCall(
        SZrState *state, const SZrFunction *function,
        const SZrFunctionCallSiteCacheEntry *entry, TZrStackValuePointer callWindow) {
    SZrString *memberName;
    if (state == ZR_NULL || function == ZR_NULL || entry == ZR_NULL || callWindow == ZR_NULL)
        return ZR_NULL;
    if (!ZR_FUNCTION_CALLSITE_CACHE_HAS_OPTIONAL_RECEIVER(entry->kind)) return callWindow;
    if (entry->argumentCount == 0u || function->memberEntries == ZR_NULL ||
        entry->memberEntryIndex >= function->memberEntryLength) return ZR_NULL;
    memberName = function->memberEntries[entry->memberEntryIndex].symbol;
    if (memberName == ZR_NULL) return ZR_NULL;
    if (ZrCore_Object_MemberCallUsesReceiver(state,
            ZrCore_Stack_GetValueNoProfile(callWindow + 1), memberName,
            ZrCore_Stack_GetValueNoProfile(callWindow))) return callWindow;
    /* Advance the callable, rather than moving/duplicating owned arguments. */
    ZrCore_Stack_CopyValue(state, callWindow + 1, ZrCore_Stack_GetValueNoProfile(callWindow));
    return callWindow + 1;
}
