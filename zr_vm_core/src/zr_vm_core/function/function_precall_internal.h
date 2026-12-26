#ifndef ZR_VM_CORE_FUNCTION_PRECALL_INTERNAL_H
#define ZR_VM_CORE_FUNCTION_PRECALL_INTERNAL_H

#include "zr_vm_core/call_info.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/state.h"

static ZR_FORCE_INLINE TZrBool function_precall_value_is_plain_scalar(const SZrTypeValue *value) {
    return (TZrBool)(value != ZR_NULL && value->isNative && !value->isGarbageCollectable &&
                     value->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE &&
                     value->ownershipControl == ZR_NULL && value->ownershipWeakRef == ZR_NULL &&
                     (ZR_VALUE_IS_TYPE_INT(value->type) || ZR_VALUE_IS_TYPE_FLOAT(value->type) ||
                      value->type == ZR_VALUE_TYPE_BOOL || value->type == ZR_VALUE_TYPE_NULL));
}

/* A reference without ownership that a value copy stores bit for bit. Struct
 * objects are excluded because copying one can clone it. */
static ZR_FORCE_INLINE TZrBool function_precall_value_is_plain_reference(const SZrTypeValue *value) {
    return (TZrBool)(value != ZR_NULL && value->isGarbageCollectable && value->value.object != ZR_NULL &&
                     value->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE &&
                     value->ownershipControl == ZR_NULL && value->ownershipWeakRef == ZR_NULL &&
                     (value->type != ZR_VALUE_TYPE_OBJECT ||
                      ((const SZrObject *)value->value.object)->internalType != ZR_OBJECT_INTERNAL_TYPE_STRUCT));
}

/* Calls from one packed frame into another. The callable and its arguments are read from the packed
 * slots of callInfo that start at functionSlot, and are written straight into the new frame. Returns
 * null, with the caller's frame unchanged, when the call needs the general path. */
SZrCallInfo *function_try_enter_packed_frame(struct SZrState *state,
                                             SZrCallInfo *callInfo,
                                             TZrUInt32 functionSlot,
                                             TZrSize argumentsCount,
                                             TZrStackValuePointer returnDestination);

/* Replaces the packed frame of a tail call with the packed frame of its callee. The callable and its
 * arguments are read from the packed slots that start at functionSlot. The caller has checked that
 * the frame has no exception handler and nothing to close. Returns false, with nothing changed, when
 * the call needs the general path. */
TZrBool function_try_reuse_packed_tail_frame(struct SZrState *state,
                                             SZrCallInfo *callInfo,
                                             TZrUInt32 functionSlot,
                                             TZrSize argumentsCount);

static ZR_FORCE_INLINE TZrBool function_precall_values_are_identical(const SZrTypeValue *left,
                                                                     const SZrTypeValue *right) {
    return (TZrBool)(left->type == right->type &&
                     left->value.nativeObject.nativeUInt64 == right->value.nativeObject.nativeUInt64 &&
                     left->isGarbageCollectable == right->isGarbageCollectable && left->isNative == right->isNative &&
                     left->ownershipKind == right->ownershipKind &&
                     left->ownershipControl == right->ownershipControl &&
                     left->ownershipWeakRef == right->ownershipWeakRef);
}

static ZR_FORCE_INLINE void function_set_call_info_frame_storage_slot_count(
        SZrCallInfo *callInfo,
        TZrSize frameStorageSlotCount) {
    TZrUInt32 encodedCount = 0u;

    ZR_ASSERT(callInfo != ZR_NULL);

    if (frameStorageSlotCount < (TZrSize)0x00ffffffu) {
        encodedCount = (TZrUInt32)frameStorageSlotCount + 1u;
    }
    callInfo->frameStorageSlotCountPlusOne[0] =
            (TZrUInt8)(encodedCount & 0xffu);
    callInfo->frameStorageSlotCountPlusOne[1] =
            (TZrUInt8)((encodedCount >> 8u) & 0xffu);
    callInfo->frameStorageSlotCountPlusOne[2] =
            (TZrUInt8)((encodedCount >> 16u) & 0xffu);
}

static ZR_FORCE_INLINE void function_clear_call_info_frame_storage_slot_count(
        SZrCallInfo *callInfo) {
    ZR_ASSERT(callInfo != ZR_NULL);

    callInfo->frameStorageSlotCountPlusOne[0] = 0u;
    callInfo->frameStorageSlotCountPlusOne[1] = 0u;
    callInfo->frameStorageSlotCountPlusOne[2] = 0u;
}

static ZR_FORCE_INLINE void function_init_vm_call_info_exact_args_steady_state_inline(
        SZrCallInfo *callInfo,
        SZrCallInfo *previous,
        TZrStackValuePointer basePointer,
        TZrStackValuePointer topPointer,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination,
        TZrSize frameStorageSlotCount,
        const TZrInstruction *programCounter) {
    ZR_ASSERT(callInfo != ZR_NULL);

    /*
     * Hot KNOWN_VM call sites repeatedly land on the same exact-args, no-entry-
     * clear, no-debug-hook shape. Keep the reused call info writes as narrow as
     * possible so the dispatch loop can inline this setup directly.
     */
    callInfo->functionBase.valuePointer = basePointer;
    callInfo->functionTop.valuePointer = topPointer;
    callInfo->previous = previous;
    callInfo->expectedReturnCount = resultCount;
    callInfo->callStatus = ZR_CALL_STATUS_NONE;
    callInfo->metadataFunction = ZR_NULL;
    ZrCore_Value_ResetAsNullNoProfile(&callInfo->interpreterGenericContext);
    ZrCore_Value_ResetAsNullNoProfile(&callInfo->interpreterGenericMethodContext);
    callInfo->context.context.programCounter = programCounter;
    callInfo->context.context.trap = ZR_DEBUG_SIGNAL_NONE;
    callInfo->context.context.variableArgumentCount = 0u;
    callInfo->yieldContext.returnValueCount = 0u;
    callInfo->returnDestination = returnDestination;
    callInfo->returnDestinationReusableOffset = 0;
    callInfo->hasReturnDestination = returnDestination != ZR_NULL;
    callInfo->argumentSourceFrameBase.valuePointer = ZR_NULL;
    callInfo->argumentSourceFrameBaseReusableOffset = 0;
    callInfo->argumentSourceStartSlot = 0;
    callInfo->hasArgumentSourceFrame = ZR_FALSE;
    function_set_call_info_frame_storage_slot_count(
            callInfo, frameStorageSlotCount);
}

static ZR_FORCE_INLINE TZrBool function_precall_has_inline_frame_parameters(const struct SZrFunction *function) {
    if (function == ZR_NULL || function->frameSlotLayouts == ZR_NULL) {
        return ZR_FALSE;
    }
    if (ZrCore_Function_HasDirectValueFrameSlotSummary(function)) {
        return ZR_FALSE;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *layout = &function->frameSlotLayouts[index];

        if (layout->isParameter &&
            layout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            return ZR_TRUE;
        }
    }

    return ZR_FALSE;
}

static ZR_FORCE_INLINE SZrCallInfo *function_try_pre_call_prepared_resolved_vm_exact_args_steady_state_inline(
        struct SZrState *state,
        TZrStackValuePointer stackPointer,
        struct SZrFunction *function,
        TZrSize argumentsCount,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination) {
    SZrCallInfo *callInfo;
    SZrCallInfo *previousCallInfo;
    TZrSize stackSize;
    TZrSize frameStorageSlotCount;
    TZrUInt32 exactArgsClearStackSizePlusOne;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(stackPointer != ZR_NULL);
    ZR_ASSERT(function != ZR_NULL);

    exactArgsClearStackSizePlusOne = (TZrUInt32)argumentsCount + 1u;
    if (ZR_UNLIKELY(state->debugHookSignal != 0u || function->hasVariableArguments ||
                    function->parameterCount != argumentsCount ||
                    function->vmEntryClearStackSizePlusOne != exactArgsClearStackSizePlusOne ||
                    function_precall_has_inline_frame_parameters(function))) {
        return ZR_NULL;
    }

    stackSize = function->stackSize;
    frameStorageSlotCount = ZrCore_Function_GetFrameStorageSlotCount(function);
    if (ZR_UNLIKELY(frameStorageSlotCount != stackSize)) {
        return ZR_NULL;
    }

    ZR_ASSERT(state->stackTop.valuePointer == stackPointer + 1 + argumentsCount);
    if (ZR_UNLIKELY(state->stackTail.valuePointer - stackPointer < (TZrMemoryOffset)(stackSize + 1u))) {
        return ZR_NULL;
    }

    previousCallInfo = state->callInfoList;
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
                                                              stackPointer + 1 + stackSize,
                                                              resultCount,
                                                              returnDestination,
                                                              stackSize,
                                                              function->instructionsList);
    callInfo->metadataFunction = function;
    state->callInfoList = callInfo;
    ZR_ASSERT(callInfo->functionTop.valuePointer <= state->stackTail.valuePointer);
    return callInfo;
}

#endif // ZR_VM_CORE_FUNCTION_PRECALL_INTERNAL_H
