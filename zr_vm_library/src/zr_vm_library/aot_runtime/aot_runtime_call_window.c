#include "aot_runtime_internal.h"

#include "zr_vm_core/call_info.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/ownership.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/value.h"

TZrBool aot_runtime_value_is_struct_object(SZrState *state, const SZrTypeValue *value) {
    const SZrObject *object;

    if (value == ZR_NULL || value->type != ZR_VALUE_TYPE_OBJECT || value->value.object == ZR_NULL) {
        return ZR_FALSE;
    }
    object = ZR_CAST_OBJECT(state, value->value.object);
    return (TZrBool)(object->internalType == ZR_OBJECT_INTERNAL_TYPE_STRUCT);
}

TZrBool aot_runtime_argument_needs_object(const SZrFunction *callee, TZrUInt32 argument) {
    const SZrFunctionFrameSlotLayout *parameter;

    if (callee == ZR_NULL || (callee->hasVariableArguments && argument >= callee->parameterCount)) {
        return ZR_TRUE;
    }
    parameter = ZrCore_Function_FindFrameSlotLayout(callee, argument);
    return (TZrBool)(parameter == ZR_NULL ||
                     parameter->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT);
}

TZrBool aot_runtime_call_updates_object_receiver(const SZrFunction *callee,
                                                 const SZrFunction *caller,
                                                 TZrUInt32 receiverSlot,
                                                 TZrUInt32 argumentCount) {
    const SZrFunctionFrameSlotLayout *parameter;
    const SZrFunctionFrameSlotLayout *source;

    if (argumentCount == 0u || callee == ZR_NULL || caller == ZR_NULL ||
        ZrCore_Function_HasDirectValueFrameSlotSummary(callee)) {
        return ZR_FALSE;
    }
    parameter = ZrCore_Function_FindFrameSlotLayout(callee, 0u);
    source = ZrCore_Function_FindFrameSlotLayout(caller, receiverSlot);
    return (TZrBool)(parameter != ZR_NULL && parameter->isParameter &&
                     parameter->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT &&
                     (parameter->reserved0 & ZR_FUNCTION_FRAME_SLOT_FLAG_BORROWED_ALIAS) == 0u &&
                     source != ZR_NULL && source->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE);
}

void aot_runtime_refresh_argument_storage(SZrState *state,
                                          const SZrFunction *caller,
                                          TZrStackValuePointer callerBase,
                                          TZrUInt32 firstSlot,
                                          TZrUInt32 argumentCount) {
    for (TZrUInt32 slot = firstSlot; slot - firstSlot < argumentCount; slot++) {
        const SZrFunctionFrameSlotLayout *layout = ZrCore_Function_FindFrameSlotLayout(caller, slot);
        const SZrTypeValue *dense = ZrCore_Stack_GetValue(callerBase + slot);
        SZrTypeValue *stored;
        SZrStackFramePlace place;

        if (layout == ZR_NULL || layout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            layout->byteSize < (TZrUInt32)sizeof(SZrTypeValue) ||
            dense->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||
            !ZrCore_Function_MakeFrameSlotPlace(state, caller, callerBase, slot, &place)) {
            continue;
        }
        stored = (SZrTypeValue *)place.address;
        /* With empty storage the core reads a plain value from the dense slot, but it looks for a struct
         * only in the storage. An earlier value of the slot must also give way to null. */
        if ((!ZR_VALUE_IS_TYPE_NULL(stored->type) || aot_runtime_value_is_struct_object(state, dense)) &&
            stored->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE &&
            !ZrCore_Value_SlotsOverlapNoProfile(stored, dense)) {
            *stored = *dense;
        }
    }
}

/* The callable and its arguments sit in the caller's dense slots, below the caller's physical frame
 * storage. A callee started there would run over that storage: entering a native function clears the
 * stack above its arguments. The interpreter stages every call above the frame, and so does this. */
TZrBool aot_runtime_call_above_frame(SZrState *state,
                                     ZrAotGeneratedFrame *frame,
                                     TZrUInt32 destinationSlot,
                                     TZrUInt32 functionSlot,
                                     TZrUInt32 argumentCount,
                                     FZrNativeFunction resolvedNative) {
    const TZrSize valueCount = (TZrSize)argumentCount + 1u;
    SZrCallInfo *callInfo = state->callInfoList;
    TZrStackValuePointer window = ZrCore_Function_GetCallInfoFrameStorageTop(state, callInfo);
    TZrStackValuePointer callerBase;
    SZrFunctionStackAnchor windowAnchor;
    SZrTypeValue *callable;
    TZrBool ownsArguments;
    TZrBool hasInlineArguments = ZR_FALSE;
    TZrBool updatesReceiver;

    if (window == ZR_NULL || window < state->stackTop.valuePointer) {
        window = state->stackTop.valuePointer;
    }
    window = ZrCore_Function_CheckStackAndGc(state, valueCount, window);
    if (window == ZR_NULL) {
        return ZR_FALSE;
    }
    for (TZrSize offset = 0u; offset < valueCount; offset++) {
        ZrCore_Value_ResetAsNullNoProfile(ZrCore_Stack_GetValue(window + offset));
    }
    state->stackTop.valuePointer = window + valueCount;
    ZrCore_Function_StackAnchorInit(state, window, &windowAnchor);

    for (TZrUInt32 offset = 0u; offset <= argumentCount; offset++) {
        const SZrFunction *caller = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo);
        const SZrFunctionFrameSlotLayout *layout =
                caller != ZR_NULL ? ZrCore_Function_FindFrameSlotLayout(caller, functionSlot + offset) : ZR_NULL;

        if (offset != 0u && layout != ZR_NULL &&
            layout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            const SZrTypeValue *dense =
                    ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer + 1 + functionSlot + offset);

            /* The compiler may reuse a struct slot for a plain value, which lives in the dense slot. */
            if (ZR_VALUE_IS_TYPE_NULL(dense->type) || aot_runtime_value_is_struct_object(state, dense)) {
                const SZrFunction *callee =
                        ZrCore_Closure_GetMetadataFunctionFromValue(state, ZrCore_Stack_GetValue(window));

                if (aot_runtime_argument_needs_object(callee, offset - 1u)) {
                    if (!ZrCore_Function_CopyFrameSlotInlineToObjectValue(state,
                                                                          caller,
                                                                          callInfo->functionBase.valuePointer + 1,
                                                                          functionSlot + offset,
                                                                          ZrCore_Stack_GetValue(window + offset))) {
                        return ZR_FALSE;
                    }
                } else {
                    hasInlineArguments = ZR_TRUE;
                }
                continue;
            }
            hasInlineArguments = ZR_TRUE;
        }
        /* Copying an owned value may move the stack. */
        callerBase = callInfo->functionBase.valuePointer + 1;
        aot_runtime_copy_direct_call_staging_value(state,
                                                   ZrCore_Stack_GetValue(window + offset),
                                                   ZrCore_Stack_GetValue(callerBase + functionSlot + offset));
        window = ZrCore_Function_StackAnchorRestore(state, &windowAnchor);
        if (window == ZR_NULL) {
            return ZR_FALSE;
        }
    }

    /* A script callee drops its own parameters. A native one leaves them in the window. */
    callable = ZrCore_Stack_GetValue(window);
    ownsArguments = (TZrBool)(callable->isNative &&
                              ZrCore_Closure_GetMetadataFunctionFromValue(state, callable) == ZR_NULL);
    updatesReceiver = (TZrBool)(!hasInlineArguments &&
                                aot_runtime_call_updates_object_receiver(
                                        ZrCore_Closure_GetMetadataFunctionFromValue(state, callable),
                                        ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo),
                                        functionSlot + 1u,
                                        argumentCount));
    if (hasInlineArguments) {
        aot_runtime_refresh_argument_storage(state,
                                             ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo),
                                             callInfo->functionBase.valuePointer + 1,
                                             functionSlot + 1u,
                                             argumentCount);
        ZrCore_Function_CallWithArgumentSource(
                state, window, 1u, callInfo->functionBase.valuePointer + 1, functionSlot + 1u);
    } else if (resolvedNative != ZR_NULL) {
        ZrCore_Function_CallResolvedNative(state, window, 1u, resolvedNative);
    } else {
        ZrCore_Function_Call(state, window, 1u);
    }

    window = ZrCore_Function_StackAnchorRestore(state, &windowAnchor);
    callInfo = state->callInfoList;
    if (window == ZR_NULL || state->threadStatus != ZR_THREAD_STATUS_FINE || callInfo == ZR_NULL ||
        callInfo->functionBase.valuePointer == ZR_NULL || callInfo->functionTop.valuePointer == ZR_NULL) {
        return ZR_FALSE;
    }

    /* Keep the window live while owners are released: a release can run script code. */
    state->stackTop.valuePointer = window + valueCount;
    if (updatesReceiver) {
        /* The core left the updated struct in the window, as for a caller without frame layouts. */
        ZrCore_Value_Copy(state,
                          ZrCore_Stack_GetValue(callInfo->functionBase.valuePointer + 1 + functionSlot + 1u),
                          ZrCore_Stack_GetValue(window + 1));
        window = ZrCore_Function_StackAnchorRestore(state, &windowAnchor);
        if (window == ZR_NULL) {
            return ZR_FALSE;
        }
    }
    if (!ownsArguments) {
        for (TZrSize offset = 1u; offset < valueCount; offset++) {
            ZrCore_Value_ResetAsNullNoProfile(ZrCore_Stack_GetValue(window + offset));
        }
    }
    callerBase = callInfo->functionBase.valuePointer + 1;
    ZrCore_Value_AssignMaterializedStackValueNoProfile(
            state, ZrCore_Stack_GetValue(callerBase + destinationSlot), ZrCore_Stack_GetValue(window));
    for (TZrSize offset = 0u; offset < valueCount; offset++) {
        window = ZrCore_Function_StackAnchorRestore(state, &windowAnchor);
        if (window == ZR_NULL) {
            return ZR_FALSE;
        }
        aot_runtime_discard_direct_call_window(state, window + offset, 1u);
    }

    frame->callInfo = callInfo;
    frame->slotBase = callInfo->functionBase.valuePointer + 1;
    state->stackTop.valuePointer = callInfo->functionTop.valuePointer;
    aot_runtime_store_struct_result_inline(
            state, frame, destinationSlot, ZrCore_Stack_GetValue(frame->slotBase + destinationSlot));
    return ZR_TRUE;
}
