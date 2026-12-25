#include "aot_runtime_internal.h"

#include "zr_vm_core/call_info.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"

/* A value that a copy stores bit for bit: no owner, and not a struct object that a copy may clone. */
static ZR_FORCE_INLINE TZrBool value_is_plain(const SZrTypeValue *value) {
    return (TZrBool)(value->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE && value->ownershipControl == ZR_NULL &&
                     value->ownershipWeakRef == ZR_NULL &&
                     (!value->isGarbageCollectable || value->type != ZR_VALUE_TYPE_OBJECT ||
                      (value->value.object != ZR_NULL &&
                       ((const SZrObject *)value->value.object)->internalType != ZR_OBJECT_INTERNAL_TYPE_STRUCT)));
}

/* A closure made by generated code already names its entry and holds its captures. A callee without
 * captures never reads the callable again, so any value for the same function will do. Without a thunk the
 * general path leaves the callable as it is too. */
static ZR_FORCE_INLINE TZrBool callable_names_entry(SZrState *state,
                                                    const SZrTypeValue *callable,
                                                    const SZrFunction *callee,
                                                    FZrAotEntryThunk thunk) {
    const SZrClosureNative *closure;

    if (callee->closureValueLength == 0u || thunk == ZR_NULL) {
        return (TZrBool)(ZrCore_Closure_GetMetadataFunctionFromValue(state, callable) == callee);
    }
    if (callable->type != ZR_VALUE_TYPE_CLOSURE || !callable->isNative || !callable->isGarbageCollectable ||
        callable->value.object == ZR_NULL) {
        return ZR_FALSE;
    }
    closure = ZR_CAST_NATIVE_CLOSURE(state, callable->value.object);
    return (TZrBool)(closure->nativeFunction == (FZrNativeFunction)thunk && closure->aotShimFunction == callee &&
                     closure->closureValueCount == callee->closureValueLength);
}

TZrBool aot_runtime_frame_has_open_values(const SZrState *state, TZrStackValuePointer frameBase) {
    const SZrClosureValue *open = state->stackClosureValueList;

    /* Open captures are listed from the highest stack slot down. */
    return (TZrBool)((open != ZR_NULL && open->value.valuePointer >= frameBase) ||
                     state->toBeClosedValueList.valuePointer >= frameBase);
}

SZrCallInfo *aot_runtime_try_enter_plain_call(SZrState *state,
                                              const ZrAotGeneratedFrame *frame,
                                              TZrUInt32 destinationSlot,
                                              TZrUInt32 functionSlot,
                                              TZrUInt32 argumentCount,
                                              SZrFunction *callee,
                                              FZrAotEntryThunk calleeThunk,
                                              TZrSize calleeSlotCount) {
    SZrCallInfo *caller = state->callInfoList;
    const SZrFunction *callerFunction = frame->function;
    const TZrUInt32 callerSlotCount = frame->generatedFrameSlotCount;
    TZrStackValuePointer savedTop = state->stackTop.valuePointer;
    TZrStackValuePointer source;
    TZrStackValuePointer window;
    TZrSize storageSlotCount;
    SZrCallInfo *callInfo;

    if (state->debugHookSignal != 0u || frame->callInfo != caller || caller->next == ZR_NULL ||
        frame->slotBase != caller->functionBase.valuePointer + 1 ||
        (caller->metadataFunction != ZR_NULL && caller->metadataFunction != callerFunction) ||
        destinationSlot >= callerSlotCount || functionSlot >= callerSlotCount ||
        argumentCount >= callerSlotCount - functionSlot || callee->hasVariableArguments ||
        callee->parameterCount != argumentCount ||
        !ZrCore_Function_HasDirectValueFrameSlotSummary(callerFunction) ||
        !ZrCore_Function_HasDirectValueFrameSlotSummary(callee)) {
        return ZR_NULL;
    }
    source = frame->slotBase + functionSlot;
    if (savedTop < source + 1 + argumentCount ||
        !callable_names_entry(state, ZrCore_Stack_GetValueNoProfile(source), callee, calleeThunk)) {
        return ZR_NULL;
    }
    for (TZrUInt32 index = 0u; index <= argumentCount; index++) {
        if (!value_is_plain(ZrCore_Stack_GetValueNoProfile(source + index))) return ZR_NULL;
    }

    window = ZrCore_Function_GetCallInfoFrameStorageTop(state, caller);
    if (window == ZR_NULL || window < savedTop) window = savedTop;
    storageSlotCount = ZrCore_Function_GetFrameStorageSlotCount(callee);
    if (storageSlotCount < calleeSlotCount) storageSlotCount = calleeSlotCount;
    if (state->stackTail.valuePointer - window < (TZrMemoryOffset)(storageSlotCount + 1u)) {
        return ZR_NULL;
    }

    for (TZrUInt32 index = 0u; index <= argumentCount; index++) {
        *ZrCore_Stack_GetValueNoProfile(window + index) = *ZrCore_Stack_GetValueNoProfile(source + index);
    }
    state->stackTop.valuePointer = window + 1 + argumentCount;
    callInfo = ZrCore_Function_PreCallPreparedResolvedVmFunction(
            state, window, callee, argumentCount, 1u, frame->slotBase + destinationSlot);
    if (callInfo == ZR_NULL) {
        state->stackTop.valuePointer = savedTop;
        return ZR_NULL;
    }
    if (callInfo->functionTop.valuePointer < window + 1 + calleeSlotCount) {
        callInfo->functionTop.valuePointer = window + 1 + calleeSlotCount;
    }
    return callInfo;
}

TZrBool aot_runtime_try_return_plain(SZrState *state, const ZrAotGeneratedFrame *frame, TZrUInt32 sourceSlot) {
    SZrCallInfo *callInfo;
    const SZrFunction *function;
    TZrStackValuePointer base;
    const SZrTypeValue *value;
    SZrTypeValue *result;

    if (state == ZR_NULL || frame == ZR_NULL || frame->callInfo == ZR_NULL || frame->function == ZR_NULL ||
        frame->callInfo != state->callInfoList || sourceSlot >= frame->generatedFrameSlotCount) {
        return ZR_FALSE;
    }
    callInfo = frame->callInfo;
    function = frame->function;
    base = callInfo->functionBase.valuePointer;
    if (base == ZR_NULL || frame->slotBase != base + 1 || !ZrCore_Function_HasDirectValueFrameSlotSummary(function) ||
        aot_runtime_frame_has_open_values(state, base + 1) ||
        (state->exceptionHandlerStackLength != 0u &&
         state->exceptionHandlerStack[state->exceptionHandlerStackLength - 1u].callInfo == callInfo)) {
        return ZR_FALSE;
    }
    /* A constructor returns its receiver instead of the value. */
    if (function->functionName != ZR_NULL &&
        ZrCore_NativeString_Compare(ZrCore_String_GetNativeString(function->functionName), "constructor") == 0) {
        return ZR_FALSE;
    }
    value = ZrCore_Stack_GetValueNoProfile(frame->slotBase + sourceSlot);
    result = ZrCore_Stack_GetValueNoProfile(base);
    if (!value_is_plain(value) || !value_is_plain(result) ||
        (value->isGarbageCollectable && function->returnEscapeSlotCount != 0u)) {
        return ZR_FALSE;
    }

    *result = *value;
    state->stackTop.valuePointer = base + 1;
    return ZR_TRUE;
}
