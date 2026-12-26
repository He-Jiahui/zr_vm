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
        (!callableIsChecked &&
         !callable_names_entry(state, ZrCore_Stack_GetValueNoProfile(source), callee, calleeThunk))) {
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

/* The method that the running call instruction was linked to, when the callable is the one that the member
 * lookup before it stored. */
static ZR_FORCE_INLINE const SZrCallBindingTarget *linked_method_target(const ZrAotGeneratedFrame *frame,
                                                                        const SZrTypeValue *callable) {
    const SZrFunction *function = frame->function;
    const SZrFunctionCallSiteCacheEntry *entry;
    TZrUInt32 mapped;

    if (function->callBindingInstructionMap == ZR_NULL || function->callSiteCaches == ZR_NULL ||
        frame->currentInstructionIndex >= function->callBindingInstructionMapLength) {
        return ZR_NULL;
    }
    mapped = function->callBindingInstructionMap[frame->currentInstructionIndex];
    if (mapped == 0u || mapped > function->callSiteCacheLength) return ZR_NULL;
    entry = &function->callSiteCaches[mapped - 1u];
    if (entry->kind != (TZrUInt32)ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET ||
        entry->binding.target.targetKind != (TZrUInt32)ZR_CALL_BINDING_TARGET_AOT ||
        entry->binding.generation == 0u || entry->binding.generation != function->callBindingGeneration ||
        entry->binding.target.aot.methodInfo == ZR_NULL || !callable->isGarbageCollectable ||
        callable->value.object == ZR_NULL || callable->value.object != entry->binding.target.callableObject) {
        return ZR_NULL;
    }
    return &entry->binding.target;
}

SZrCallInfo *aot_runtime_try_enter_linked_method(SZrState *state,
                                                 const ZrAotGeneratedFrame *frame,
                                                 TZrUInt32 destinationSlot,
                                                 TZrUInt32 functionSlot,
                                                 TZrUInt32 argumentCount,
                                                 TZrUInt32 *outFunctionIndex) {
    const SZrAotCodeRegistration *registration = frame->codeRegistration;
    const SZrCallBindingTarget *target;
    SZrFunction *callee;
    TZrUInt32 index;

    if (frame->function == ZR_NULL || frame->slotBase == ZR_NULL || registration == ZR_NULL ||
        frame->functionStates == ZR_NULL || frame->functionTable == ZR_NULL ||
        functionSlot >= frame->generatedFrameSlotCount) {
        return ZR_NULL;
    }
    target = linked_method_target(frame, ZrCore_Stack_GetValueNoProfile(frame->slotBase + functionSlot));
    if (target == ZR_NULL) return ZR_NULL;
    index = target->aot.methodInfo->functionIndex;
    /* Only a method of the caller's own module: its tables are at hand. */
    if (index >= frame->functionCount || index >= registration->methodInfoCount ||
        index >= registration->functionCount || registration->methodInfos == ZR_NULL ||
        registration->functionPointers == ZR_NULL || registration->methodInfos[index] != target->aot.methodInfo ||
        registration->functionPointers[index] == ZR_NULL ||
        registration->functionPointers[index] != target->aot.thunk) {
        return ZR_NULL;
    }
    callee = linked_method_function(target->callableObject);
    if (callee == ZR_NULL || callee != frame->functionTable[index] || aot_runtime_native_stack_is_low()) {
        return ZR_NULL;
    }
    *outFunctionIndex = index;
    return enter_plain_call(state, frame, destinationSlot, functionSlot, argumentCount, callee, ZR_NULL,
                            frame->functionStates[index].frameSlotCount, ZR_TRUE);
}

TZrBool aot_runtime_try_repeat_method_lookup(SZrState *state,
                                             const SZrFunction *function,
                                             TZrUInt32 cacheIndex,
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
    /* The first lookup checked the contract, which never changes after that. */
    if (entry->runtimeHitCount == 0u || entry->kind != (TZrUInt32)ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET ||
        binding->generation == 0u || binding->generation != function->callBindingGeneration ||
        binding->contract.ownerTypeToken == 0u ||
        binding->contract.bindingKind == (TZrUInt32)ZR_CALL_BINDING_NONE ||
        binding->contract.bindingKind == (TZrUInt32)ZR_CALL_BINDING_VIRTUAL ||
        binding->contract.bindingKind == (TZrUInt32)ZR_CALL_BINDING_INTERFACE ||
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
