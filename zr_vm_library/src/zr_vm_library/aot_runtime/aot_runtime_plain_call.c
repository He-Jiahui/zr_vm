#include "aot_runtime_internal.h"

#include "zr_vm_core/call_binding.h"
#include "zr_vm_core/call_info.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"

#include <string.h>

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

/* Whether the running frame can enter a callee with a fixed number of plain arguments directly. */
static ZR_FORCE_INLINE TZrBool plain_call_is_possible(const SZrState *state,
                                                      const ZrAotGeneratedFrame *frame,
                                                      TZrUInt32 destinationSlot,
                                                      TZrUInt32 argumentCount,
                                                      const SZrFunction *callee) {
    const SZrCallInfo *caller = state->callInfoList;
    const SZrFunction *callerFunction = frame->function;

    return (TZrBool)(state->debugHookSignal == 0u && frame->callInfo == caller && caller->next != ZR_NULL &&
                     frame->slotBase == caller->functionBase.valuePointer + 1 &&
                     (caller->metadataFunction == ZR_NULL || caller->metadataFunction == callerFunction) &&
                     destinationSlot < frame->generatedFrameSlotCount && !callee->hasVariableArguments &&
                     callee->parameterCount == argumentCount &&
                     ZrCore_Function_HasDirectValueFrameSlotSummary(callerFunction) &&
                     ZrCore_Function_HasDirectValueFrameSlotSummary(callee));
}

/* The place above the running frame for the callable and its arguments, or null when the stack has to grow. */
static ZR_FORCE_INLINE TZrStackValuePointer plain_call_window(SZrState *state,
                                                              const SZrFunction *callee,
                                                              TZrSize calleeSlotCount) {
    TZrStackValuePointer window = ZrCore_Function_GetCallInfoFrameStorageTop(state, state->callInfoList);
    TZrSize storageSlotCount = ZrCore_Function_GetFrameStorageSlotCount(callee);

    if (window == ZR_NULL || window < state->stackTop.valuePointer) window = state->stackTop.valuePointer;
    if (storageSlotCount < calleeSlotCount) storageSlotCount = calleeSlotCount;
    return state->stackTail.valuePointer - window < (TZrMemoryOffset)(storageSlotCount + 1u) ? ZR_NULL : window;
}

/* Push the callee's frame on a filled window. Restores the stack top when that fails. */
static ZR_FORCE_INLINE SZrCallInfo *begin_plain_call(SZrState *state,
                                                     const ZrAotGeneratedFrame *frame,
                                                     TZrStackValuePointer window,
                                                     TZrUInt32 destinationSlot,
                                                     TZrUInt32 argumentCount,
                                                     SZrFunction *callee,
                                                     TZrSize calleeSlotCount) {
    TZrStackValuePointer savedTop = state->stackTop.valuePointer;
    SZrCallInfo *callInfo;

    state->stackTop.valuePointer = window + 1 + argumentCount;
    callInfo = ZrCore_Function_TryPreCallPlainArguments(
            state, window, callee, argumentCount, 1u, frame->slotBase + destinationSlot);
    if (callInfo == ZR_NULL) {
        callInfo = ZrCore_Function_PreCallPreparedResolvedVmFunction(
                state, window, callee, argumentCount, 1u, frame->slotBase + destinationSlot);
    }
    if (callInfo == ZR_NULL) {
        state->stackTop.valuePointer = savedTop;
        return ZR_NULL;
    }
    if (callInfo->functionTop.valuePointer < window + 1 + calleeSlotCount) {
        callInfo->functionTop.valuePointer = window + 1 + calleeSlotCount;
    }
    return callInfo;
}

/* callableIsChecked: the caller knows that the callable names the callee and holds its captures. */
static ZR_FORCE_INLINE SZrCallInfo *enter_plain_call(SZrState *state,
                                                     const ZrAotGeneratedFrame *frame,
                                                     TZrUInt32 destinationSlot,
                                                     TZrUInt32 functionSlot,
                                                     TZrUInt32 argumentCount,
                                                     SZrFunction *callee,
                                                     FZrAotEntryThunk calleeThunk,
                                                     TZrSize calleeSlotCount,
                                                     TZrBool callableIsChecked) {
    const TZrUInt32 callerSlotCount = frame->generatedFrameSlotCount;
    TZrStackValuePointer source;
    TZrStackValuePointer window;

    if (!plain_call_is_possible(state, frame, destinationSlot, argumentCount, callee) ||
        functionSlot >= callerSlotCount || argumentCount >= callerSlotCount - functionSlot) {
        return ZR_NULL;
    }
    source = frame->slotBase + functionSlot;
    if (state->stackTop.valuePointer < source + 1 + argumentCount ||
        (!callableIsChecked &&
         !callable_names_entry(state, ZrCore_Stack_GetValueNoProfile(source), callee, calleeThunk))) {
        return ZR_NULL;
    }
    for (TZrUInt32 index = 0u; index <= argumentCount; index++) {
        if (!value_is_plain(ZrCore_Stack_GetValueNoProfile(source + index))) return ZR_NULL;
    }

    window = plain_call_window(state, callee, calleeSlotCount);
    if (window == ZR_NULL) return ZR_NULL;
    for (TZrUInt32 index = 0u; index <= argumentCount; index++) {
        *ZrCore_Stack_GetValueNoProfile(window + index) = *ZrCore_Stack_GetValueNoProfile(source + index);
    }
    return begin_plain_call(state, frame, window, destinationSlot, argumentCount, callee, calleeSlotCount);
}

SZrCallInfo *aot_runtime_try_enter_plain_call(SZrState *state,
                                              const ZrAotGeneratedFrame *frame,
                                              TZrUInt32 destinationSlot,
                                              TZrUInt32 functionSlot,
                                              TZrUInt32 argumentCount,
                                              SZrFunction *callee,
                                              FZrAotEntryThunk calleeThunk,
                                              TZrSize calleeSlotCount) {
    return enter_plain_call(state, frame, destinationSlot, functionSlot, argumentCount, callee, calleeThunk,
                            calleeSlotCount, ZR_FALSE);
}

/* The function behind a linked method: a method without captures is linked as the function itself. */
static ZR_FORCE_INLINE SZrFunction *linked_method_function(SZrRawObject *object) {
    if (object->type == ZR_RAW_OBJECT_TYPE_FUNCTION && !object->isNative) return (SZrFunction *)object;
    if (object->type == ZR_RAW_OBJECT_TYPE_CLOSURE && object->isNative &&
        ((const SZrClosureNative *)object)->nativeFunction != ZR_NULL) {
        return ((const SZrClosureNative *)object)->aotShimFunction;
    }
    return ZR_NULL;
}

/* One plus the call site that the running call instruction is linked through, or 0 when it is not linked. */
static ZR_FORCE_INLINE TZrUInt32 linked_call_site(const ZrAotGeneratedFrame *frame) {
    const SZrFunction *function = frame->function;

    return function->callBindingInstructionMap != ZR_NULL &&
                           frame->currentInstructionIndex < function->callBindingInstructionMapLength
                   ? function->callBindingInstructionMap[frame->currentInstructionIndex]
                   : 0u;
}

/* The method that a call site was linked to, when the callable is the one that the member lookup before the
 * call stored. */
static ZR_FORCE_INLINE const SZrCallBindingTarget *linked_method_target(const SZrFunction *function,
                                                                        TZrUInt32 callSite,
                                                                        const SZrTypeValue *callable) {
    const SZrFunctionCallSiteCacheEntry *entry;

    if (function->callSiteCaches == ZR_NULL || callSite > function->callSiteCacheLength) return ZR_NULL;
    entry = &function->callSiteCaches[callSite - 1u];
    if (entry->kind != (TZrUInt32)ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET ||
        entry->binding.target.targetKind != (TZrUInt32)ZR_CALL_BINDING_TARGET_AOT ||
        entry->binding.generation == 0u || entry->binding.generation != function->callBindingGeneration ||
        entry->binding.target.aot.methodInfo == ZR_NULL || !callable->isGarbageCollectable ||
        callable->value.object == ZR_NULL || callable->value.object != entry->binding.target.callableObject) {
        return ZR_NULL;
    }
    return &entry->binding.target;
}

/* Whether the receiver chose the callable: the lookup before the call has found and checked it. */
static ZR_FORCE_INLINE TZrBool receiver_chose_callable(const SZrFunction *function, TZrUInt32 callSite) {
    const SZrFunctionCallSiteCacheEntry *entry;

    if (function->callSiteCaches == ZR_NULL || callSite > function->callSiteCacheLength) return ZR_FALSE;
    entry = &function->callSiteCaches[callSite - 1u];
    return (TZrBool)(entry->kind == (TZrUInt32)ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET &&
                     (entry->binding.contract.bindingKind == (TZrUInt32)ZR_CALL_BINDING_VIRTUAL ||
                      entry->binding.contract.bindingKind == (TZrUInt32)ZR_CALL_BINDING_INTERFACE) &&
                     entry->binding.target.targetKind != (TZrUInt32)ZR_CALL_BINDING_TARGET_AOT &&
                     entry->binding.generation != 0u && entry->binding.generation == function->callBindingGeneration);
}

SZrCallInfo *aot_runtime_try_enter_module_call(SZrState *state,
                                               const ZrAotGeneratedFrame *frame,
                                               TZrUInt32 destinationSlot,
                                               TZrUInt32 functionSlot,
                                               TZrUInt32 argumentCount,
                                               TZrUInt32 *outFunctionIndex) {
    const SZrAotCodeRegistration *registration = frame->codeRegistration;
    const SZrTypeValue *callable;
    SZrFunction *callee;
    TZrUInt32 callSite;
    TZrUInt32 index;

    if (frame->function == ZR_NULL || frame->slotBase == ZR_NULL || registration == ZR_NULL ||
        registration->functionPointers == ZR_NULL || frame->functionStates == ZR_NULL ||
        frame->functionTable == ZR_NULL || functionSlot >= frame->generatedFrameSlotCount) {
        return ZR_NULL;
    }
    callable = ZrCore_Stack_GetValueNoProfile(frame->slotBase + functionSlot);
    callSite = linked_call_site(frame);
    if (callSite != 0u && !receiver_chose_callable(frame->function, callSite)) {
        const SZrCallBindingTarget *target = linked_method_target(frame->function, callSite, callable);

        if (target == ZR_NULL) return ZR_NULL;
        index = target->aot.methodInfo->functionIndex;
        if (index >= registration->methodInfoCount || index >= registration->functionCount ||
            registration->methodInfos == ZR_NULL || registration->methodInfos[index] != target->aot.methodInfo ||
            registration->functionPointers[index] != target->aot.thunk) {
            return ZR_NULL;
        }
        callee = linked_method_function(target->callableObject);
        if (callee == ZR_NULL) return ZR_NULL;
    } else {
        if ((callable->type != ZR_VALUE_TYPE_CLOSURE && callable->type != ZR_VALUE_TYPE_FUNCTION) ||
            !callable->isGarbageCollectable || callable->value.object == ZR_NULL) {
            return ZR_NULL;
        }
        callee = linked_method_function(callable->value.object);
        if (callee == ZR_NULL) return ZR_NULL;
        index = callee->nativeFunctionIndex;
        if (index >= registration->functionCount) return ZR_NULL;
    }
    /* Only a function of the caller's own module: its tables are at hand. */
    if (index >= frame->functionCount || frame->functionTable[index] != callee ||
        registration->functionPointers[index] == ZR_NULL || aot_runtime_native_stack_is_low()) {
        return ZR_NULL;
    }
    *outFunctionIndex = index;
    return enter_plain_call(state, frame, destinationSlot, functionSlot, argumentCount, callee, ZR_NULL,
                            frame->functionStates[index].frameSlotCount, ZR_TRUE);
}

/* The current value of a capture of the running function, or null when the general path has to find it. */
static ZR_FORCE_INLINE SZrTypeValue *running_capture(SZrState *state,
                                                     const ZrAotGeneratedFrame *frame,
                                                     TZrUInt32 slot,
                                                     TZrUInt32 captureIndex) {
    const SZrTypeValue *callable;

    if (frame == ZR_NULL || frame->slotBase == ZR_NULL || slot >= frame->generatedFrameSlotCount) return ZR_NULL;
    callable = ZrCore_Stack_GetValueNoProfile(frame->slotBase - 1);
    if (callable->type != ZR_VALUE_TYPE_CLOSURE || !callable->isNative || callable->value.object == ZR_NULL) {
        return ZR_NULL;
    }
    return ZrCore_ClosureNative_GetCaptureValue(ZR_CAST_NATIVE_CLOSURE(state, callable->value.object), captureIndex);
}

TZrBool aot_runtime_try_read_capture(SZrState *state,
                                     const ZrAotGeneratedFrame *frame,
                                     TZrUInt32 destinationSlot,
                                     TZrUInt32 captureIndex) {
    const SZrTypeValue *capture = running_capture(state, frame, destinationSlot, captureIndex);
    SZrTypeValue *destination;

    if (capture == ZR_NULL || !value_is_plain(capture)) return ZR_FALSE;
    destination = ZrCore_Stack_GetValueNoProfile(frame->slotBase + destinationSlot);
    if (!value_is_plain(destination)) return ZR_FALSE;
    *destination = *capture;
    return ZR_TRUE;
}

TZrBool aot_runtime_try_write_capture(SZrState *state,
                                      const ZrAotGeneratedFrame *frame,
                                      TZrUInt32 sourceSlot,
                                      TZrUInt32 captureIndex) {
    SZrTypeValue *capture = running_capture(state, frame, sourceSlot, captureIndex);
    const SZrTypeValue *source;

    if (capture == ZR_NULL || !value_is_plain(capture)) return ZR_FALSE;
    source = ZrCore_Stack_GetValueNoProfile(frame->slotBase + sourceSlot);
    /* Storing an object needs the write barrier. */
    if (source->isGarbageCollectable || !value_is_plain(source)) return ZR_FALSE;
    *capture = *source;
    return ZR_TRUE;
}

TZrBool aot_runtime_try_repeat_method_lookup(SZrState *state,
                                             const SZrFunction *function,
                                             TZrUInt32 cacheIndex,
                                             TZrUInt32 siteKind,
                                             const SZrTypeValue *receiver,
                                             SZrTypeValue *callable) {
    SZrFunctionCallSiteCacheEntry *entry;
    const SZrCallBinding *binding;
    const SZrCallBindingTarget *target;
    const SZrFunctionCallSitePicSlot *guard;
    const SZrObjectPrototype *owner;
    const SZrObjectPrototype *prototype;
    const SZrObject *object;
    const SZrFunction *method;

    if (function->callSiteCaches == ZR_NULL || cacheIndex >= function->callSiteCacheLength) return ZR_FALSE;
    entry = &function->callSiteCaches[cacheIndex];
    binding = &entry->binding;
    target = &binding->target;
    if (binding->contract.bindingKind == (TZrUInt32)ZR_CALL_BINDING_VIRTUAL ||
        binding->contract.bindingKind == (TZrUInt32)ZR_CALL_BINDING_INTERFACE) {
        return (TZrBool)(entry->kind == siteKind &&
                         ZrCore_CallBinding_TryRepeatDispatch(state, (SZrFunction *)function, cacheIndex, receiver,
                                                              callable));
    }
    /* The first lookup checked the contract, which never changes after that. */
    if (entry->runtimeHitCount == 0u || entry->kind != siteKind ||
        binding->generation == 0u || binding->generation != function->callBindingGeneration ||
        binding->contract.ownerTypeToken == 0u ||
        binding->contract.bindingKind == (TZrUInt32)ZR_CALL_BINDING_NONE ||
        target->targetKind != (TZrUInt32)ZR_CALL_BINDING_TARGET_AOT || target->aot.thunk == ZR_NULL ||
        target->aot.methodInfo == ZR_NULL || target->aot.invoker == ZR_NULL || target->callableObject == ZR_NULL) {
        return ZR_FALSE;
    }
    method = linked_method_function(target->callableObject);
    if (method == ZR_NULL ||
        (target->targetGeneration != 0u && method->callBindingGeneration != target->targetGeneration)) {
        return ZR_FALSE;
    }
    guard = &entry->picSlots[0];
    owner = guard->cachedOwnerPrototype;
    if (owner == ZR_NULL || owner->shapeId != guard->cachedOwnerShapeId ||
        (target->ownerLayoutGeneration != 0u && owner->layoutGeneration != target->ownerLayoutGeneration) ||
        receiver->type != ZR_VALUE_TYPE_OBJECT || receiver->isNative || receiver->value.object == ZR_NULL) {
        return ZR_FALSE;
    }
    object = ZR_CAST_OBJECT(state, receiver->value.object);
    if (object->internalType == ZR_OBJECT_INTERNAL_TYPE_OBJECT_PROTOTYPE) return ZR_FALSE;
    prototype = object->prototype;
    while (prototype != ZR_NULL && prototype != owner) prototype = prototype->superPrototype;
    if (prototype == ZR_NULL) return ZR_FALSE;

    ZrCore_Value_InitAsRawObject(state, callable, target->callableObject);
    ++entry->runtimeHitCount;
    return ZR_TRUE;
}

SZrCallInfo *aot_runtime_try_enter_accessor(SZrState *state,
                                            const ZrAotGeneratedFrame *frame,
                                            TZrUInt32 destinationSlot,
                                            TZrUInt32 receiverSlot,
                                            const TZrUInt32 *assignedSlot,
                                            TZrUInt32 cacheIndex,
                                            TZrUInt32 *outFunctionIndex) {
    const SZrAotCodeRegistration *registration = frame->codeRegistration;
    const TZrUInt32 argumentCount = assignedSlot != ZR_NULL ? 2u : 1u;
    const SZrTypeValue *receiver;
    const SZrTypeValue *assigned = ZR_NULL;
    TZrStackValuePointer window;
    SZrTypeValue callable;
    SZrFunction *callee;
    TZrUInt32 index;

    if (frame->function == ZR_NULL || frame->slotBase == ZR_NULL || registration == ZR_NULL ||
        registration->functionPointers == ZR_NULL || frame->functionStates == ZR_NULL ||
        frame->functionTable == ZR_NULL || receiverSlot >= frame->generatedFrameSlotCount ||
        (assignedSlot != ZR_NULL && *assignedSlot >= frame->generatedFrameSlotCount)) {
        return ZR_NULL;
    }
    receiver = ZrCore_Stack_GetValueNoProfile(frame->slotBase + receiverSlot);
    if (!value_is_plain(receiver)) return ZR_NULL;
    if (assignedSlot != ZR_NULL) {
        assigned = ZrCore_Stack_GetValueNoProfile(frame->slotBase + *assignedSlot);
        if (!value_is_plain(assigned)) return ZR_NULL;
    }
    if (!aot_runtime_try_repeat_method_lookup(
                state, frame->function, cacheIndex,
                (TZrUInt32)(assignedSlot != ZR_NULL ? ZR_FUNCTION_CALLSITE_CACHE_KIND_META_SET
                                                    : ZR_FUNCTION_CALLSITE_CACHE_KIND_META_GET),
                receiver, &callable)) {
        return ZR_NULL;
    }
    callee = linked_method_function(callable.value.object);
    if (callee == ZR_NULL) return ZR_NULL;
    index = callee->nativeFunctionIndex;
    if (index >= registration->functionCount || index >= frame->functionCount ||
        frame->functionTable[index] != callee || registration->functionPointers[index] == ZR_NULL ||
        aot_runtime_native_stack_is_low() ||
        !plain_call_is_possible(state, frame, destinationSlot, argumentCount, callee)) {
        return ZR_NULL;
    }
    window = plain_call_window(state, callee, frame->functionStates[index].frameSlotCount);
    if (window == ZR_NULL) return ZR_NULL;
    *ZrCore_Stack_GetValueNoProfile(window) = callable;
    *ZrCore_Stack_GetValueNoProfile(window + 1) = *receiver;
    if (assigned != ZR_NULL) *ZrCore_Stack_GetValueNoProfile(window + 2) = *assigned;
    *outFunctionIndex = index;
    return begin_plain_call(state, frame, window, destinationSlot, argumentCount, callee,
                            frame->functionStates[index].frameSlotCount);
}

static ZR_FORCE_INLINE TZrBool function_is_constructor(const SZrFunction *function) {
    static const TZrChar name[] = "constructor";
    const SZrString *functionName = function->functionName;

    return (TZrBool)(functionName != ZR_NULL && functionName->shortStringLength == sizeof(name) - 1u &&
                     memcmp(ZrCore_String_GetNativeString(functionName), name, sizeof(name) - 1u) == 0);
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
    if (function_is_constructor(function)) return ZR_FALSE;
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

TZrBool aot_runtime_try_finish_plain(SZrState *state, ZrAotGeneratedFrame *frame, const ZrAotGeneratedDirectCall *call) {
    SZrCallInfo *callee = call->calleeCallInfo;
    SZrCallInfo *caller = call->callerCallInfo;

    if (!call->prepared || callee == ZR_NULL || caller == ZR_NULL || callee != state->callInfoList ||
        callee->previous != caller || frame->callInfo != caller || state->threadStatus != ZR_THREAD_STATUS_FINE ||
        callee->functionBase.valuePointer == ZR_NULL ||
        aot_runtime_frame_has_open_values(state, callee->functionBase.valuePointer + 1) ||
        !ZrCore_Function_TryPostCallPlainResult(state, callee)) {
        return ZR_FALSE;
    }
    frame->slotBase = caller->functionBase.valuePointer + 1;
    state->stackTop.valuePointer = caller->functionTop.valuePointer;
    return ZR_TRUE;
}
