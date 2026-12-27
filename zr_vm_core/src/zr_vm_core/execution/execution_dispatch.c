//
// Dispatch loop for VM execution.
//

#include "execution/execution_internal.h"
#include "execution/execution_frame_value_slot_fast.h"
#include "execution/execution_inline_frame_copy_fast.h"
#include "execution/execution_dynamic_call_guard.h"
#include "execution/execution_checked_integer.h"
#include "execution/execution_budget_fast.h"
#include "function/function_call_spread_internal.h"
#include "function/function_precall_internal.h"
#include "function/function_bytecode_internal.h"
#include "function/function_return_internal.h"
#include "call/call_binding_inline_frame.h"
#include "object/object_internal.h"
#include "object/object_super_array_internal.h"
#include "ownership/ownership_presence.h"
#include "value/meta_internal.h"
#include "gc/gc_temporary_roots.h"

#include "zr_vm_core/closure.h"
#include "zr_vm_core/numeric_compare.h"
#include "zr_vm_core/execution_budget.h"
#include "runtime/execution_context.h"
#include "zr_vm_core/gc_domain.h"
#include "zr_vm_core/property_reference.h"
#include "zr_vm_core/profile.h"
#include "zr_vm_common/zr_aot_abi.h"

#include <stdarg.h>
#include <stdlib.h>

#define ZR_EXECUTION_SAFEPOINT_POLL_INSTRUCTION_BUDGET 256u

/* SAVE_PC for error paths, which must not add the settlement code to every opcode. */
static ZR_NO_INLINE void execution_admission_save_pc(SZrExecutionAdmission *admission) {
    execution_admission_suspend(admission);
    (*admission->callInfo)->context.context.programCounter = *admission->programCounter;
}

/* The expression result register lives in C, outside the VM stack. Publish it
 * as a local root across polls, including forwarding after a minor collection. */
static EZrExecutionBoundaryStatus execution_poll_with_result_root(
        SZrExecutionContext *context, SZrState *state,
        const TZrInstruction *resume, SZrTypeValue *result) {
    static const SZrAotGcRootSlot slot = {
        0u, 0u, 0u, 0u, ZR_AOT_GC_ROOT_LOCATION_LOCAL_ADDRESS, 0u, 0u
    };
    static const SZrAotGcRootMap map = {1u, &slot};
    SZrRawObject *root = ZrCore_Value_IsGarbageCollectable(result)
                              ? ZrCore_Value_GetRawObject(result) : ZR_NULL;
    SZrAotGcRootFrame frame;
    EZrExecutionBoundaryStatus status;
    if (root == ZR_NULL) return ZrCore_Execution_SafepointPoll(context, state, resume);
    if (!ZrCore_Gc_AotRootFramePush(state, &frame, (TZrStackValuePointer)&root, &map))
        return ZR_EXECUTION_BOUNDARY_INVALID_FRAME;
    status = ZrCore_Execution_SafepointPoll(context, state, resume);
    result->value.object = root;
    ZrCore_Gc_AotRootFramePop(state, &frame);
    return status;
}

typedef enum EZrExecutionFetchBoundary {
    ZR_EXECUTION_FETCH_CONTINUE,
    ZR_EXECUTION_FETCH_RELOAD,
    ZR_EXECUTION_FETCH_STOP
} EZrExecutionFetchBoundary;

/* Runs once per admission window, before the instruction at resume is fetched.
 * Out of line because the threaded dispatcher tests the countdown after every opcode. */
static ZR_NO_INLINE EZrExecutionFetchBoundary execution_cross_fetch_boundary(
        SZrExecutionAdmission *admission,
        SZrExecutionContext *context,
        SZrState *state,
        const SZrFunction *function,
        const TZrInstruction *resume,
        SZrTypeValue *result) {
    SZrCallInfo **callInfo = admission->callInfo;

    execution_admission_refresh(admission, state);
    if (admission->mutatorRemaining == 0u) {
        EZrExecutionBoundaryStatus status;

        admission->mutatorRemaining = ZR_EXECUTION_SAFEPOINT_POLL_INSTRUCTION_BUDGET;
        ZR_ASSERT(*callInfo == state->callInfoList);
        (*callInfo)->context.context.programCounter = resume;
        state->previousProgramCounter = (TZrUInt32)(resume - function->instructionsList);
        state->stackTop.valuePointer = (*callInfo)->functionTop.valuePointer;
        status = execution_poll_with_result_root(context, state, resume, result);
        if (status == ZR_EXECUTION_BOUNDARY_RELOADED) {
            *callInfo = context->callInfo;
            return ZR_EXECUTION_FETCH_RELOAD;
        }
        if (ZR_UNLIKELY(status != ZR_EXECUTION_BOUNDARY_OK)) {
            *callInfo = state->callInfoList;
            if (*callInfo == ZR_NULL) ZR_ABORT();
            execution_admission_save_pc(admission);
            if (execution_raise_vm_runtime_error(state, callInfo, "execution safepoint poll failed: %s",
                                                 ZrCore_Execution_BoundaryStatusName(status))) {
                return ZR_EXECUTION_FETCH_RELOAD;
            }
        }
    }
    if (!execution_admission_prepare(admission, state)) {
        (*callInfo)->context.context.programCounter = resume;
        state->stackTop.valuePointer = (*callInfo)->functionTop.valuePointer;
        ZrCore_ExecutionBudget_UnwindVmFrames(state);
        return ZR_EXECUTION_FETCH_STOP;
    }
    return ZR_EXECUTION_FETCH_CONTINUE;
}

static inline SZrTypeValue *execution_frame_value_slot_dispatch_fast_inline(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 stackSlot,
        SZrProfileRuntime *profileRuntime,
        TZrBool recordHelpers) {
    SZrTypeValue *directValue =
            execution_frame_value_slot_dispatch_try_direct_inline(
                    function,
                    frameBase,
                    stackSlot,
                    profileRuntime,
                    recordHelpers);

    return directValue != ZR_NULL
                   ? directValue
                   : execution_inline_frame_get_value_slot(
                             state, function, frameBase, stackSlot);
}

static inline SZrTypeValue *execution_frame_value_slot_signed_fast_inline(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrStackValuePointer packedDirectValueBase,
        TZrUInt32 stackSlot,
        SZrProfileRuntime *profileRuntime,
        TZrBool recordHelpers) {
    if (ZR_LIKELY(packedDirectValueBase != ZR_NULL)) {
        ZR_ASSERT(stackSlot < function->stackSize);
        if (ZR_UNLIKELY(recordHelpers)) {
            ZR_ASSERT(profileRuntime != ZR_NULL);
            profileRuntime->helperCounts[
                    ZR_PROFILE_HELPER_FRAME_VALUE_SLOT_DIRECT]++;
        }
        return ZrCore_Stack_GetValueNoProfile(
                packedDirectValueBase + stackSlot);
    }

    return execution_frame_value_slot_dispatch_fast_inline(
            state,
            function,
            frameBase,
            stackSlot,
            profileRuntime,
            recordHelpers);
}

static ZR_FORCE_INLINE TZrStackValuePointer
execution_packed_direct_value_frame_base(const SZrFunction *function,
                                         TZrStackValuePointer frameBase) {
    if (!ZrCore_Function_HasDirectValueFrameSlotSummary(function) ||
        !function->instructionsVerified || function->frameSlotLayoutLength < function->stackSize ||
        frameBase == ZR_NULL) {
        return ZR_NULL;
    }
    return (TZrStackValuePointer)((TZrByte *)frameBase +
                                  function->stackSize *
                                          sizeof(SZrTypeValueOnStack));
}

static ZR_FORCE_INLINE SZrRawObject *execution_refresh_forwarded_raw_object(SZrRawObject *rawObject);
static ZR_FORCE_INLINE SZrFunction *execution_refresh_forwarded_function(SZrFunction *function);
static ZR_FORCE_INLINE SZrClosure *execution_refresh_forwarded_closure(SZrClosure *closure);
static ZR_FORCE_INLINE SZrFunction *execution_try_resolve_stateless_vm_function_value_fast(
        SZrState *state,
        SZrTypeValue *value);
static ZR_FORCE_INLINE SZrFunction *execution_try_resolve_vm_metadata_function_fast(SZrState *state,
                                                                                     SZrTypeValue *value,
                                                                                     SZrRawObject **outCallableObject);
static ZR_FORCE_INLINE void execution_copy_value_fast(SZrState *state,
                                                      SZrTypeValue *destination,
                                                      const SZrTypeValue *source,
                                                      SZrProfileRuntime *profileRuntime,
                                                      TZrBool recordHelpers);
static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_known_vm_fast(SZrState *state,
                                                                     TZrStackValuePointer stackPointer,
                                                                     SZrTypeValue *callableValue,
                                                                     TZrSize argumentsCount,
                                                                     TZrSize resultCount,
                                                                     TZrStackValuePointer returnDestination,
                                                                     SZrProfileRuntime *profileRuntime,
                                                                     TZrBool recordHelpers);
static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_known_vm_with_argument_source_fast(
        SZrState *state,
        TZrStackValuePointer stackPointer,
        SZrTypeValue *callableValue,
        TZrSize argumentsCount,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination,
        TZrStackValuePointer argumentSourceFrameBase,
        TZrUInt32 argumentSourceStartSlot,
        SZrProfileRuntime *profileRuntime,
        TZrBool recordHelpers);
static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_known_native_fast(SZrState *state,
                                                                         TZrStackValuePointer stackPointer,
                                                                         SZrTypeValue *callableValue,
                                                                         TZrSize resultCount,
                                                                         TZrStackValuePointer returnDestination,
                                                                         SZrProfileRuntime *profileRuntime,
                                                                         TZrBool recordHelpers);
static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_prepared_resolved_vm_fast(
        SZrState *state,
        TZrStackValuePointer stackPointer,
        SZrFunction *resolvedFunction,
        TZrSize argumentsCount,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination);
static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_prepared_resolved_vm_with_argument_source_fast(
        SZrState *state,
        TZrStackValuePointer stackPointer,
        SZrFunction *resolvedFunction,
        TZrSize argumentsCount,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination,
        TZrStackValuePointer argumentSourceFrameBase,
        TZrUInt32 argumentSourceStartSlot);
static ZR_FORCE_INLINE void execution_prepare_frame_staging_destination_no_profile(SZrState *state,
                                                                                   SZrTypeValue *destination);

static ZR_FORCE_INLINE TZrBool execution_can_copy_stack_value_by_bits(const SZrTypeValue *destination,
                                                                      const SZrTypeValue *source) {
    ZR_ASSERT(destination != ZR_NULL);
    ZR_ASSERT(source != ZR_NULL);
    ZR_ASSERT(source->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||
              (source->ownershipControl == ZR_NULL && source->ownershipWeakRef == ZR_NULL));
    ZR_ASSERT(destination->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||
              (destination->ownershipControl == ZR_NULL && destination->ownershipWeakRef == ZR_NULL));
    return (TZrBool)(((TZrUInt32)source->ownershipKind | (TZrUInt32)destination->ownershipKind) ==
                     (TZrUInt32)ZR_OWNERSHIP_VALUE_KIND_NONE);
}

static ZR_FORCE_INLINE void execution_copy_value_to_ret_fast_no_profile(SZrTypeValue *destination,
                                                                         const SZrTypeValue *source) {
    ZR_ASSERT(destination != ZR_NULL);
    ZR_ASSERT(source != ZR_NULL);
    *destination = *source;
}

static ZR_FORCE_INLINE void execution_prepare_stack_destination_for_overwrite_no_profile(SZrState *state,
                                                                                         SZrTypeValue *destination) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(destination != ZR_NULL);

    ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, destination);
}

static ZR_FORCE_INLINE void execution_copy_stack_value_to_stack_fast_no_profile(SZrState *state,
                                                                                SZrTypeValue *destination,
                                                                                const SZrTypeValue *source) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(destination != ZR_NULL);
    ZR_ASSERT(source != ZR_NULL);
    if (destination == source) {
        return;
    }

    execution_prepare_stack_destination_for_overwrite_no_profile(state, destination);
    if (ZR_LIKELY(execution_can_copy_stack_value_by_bits(destination, source))) {
        *destination = *source;
        return;
    }

    ZrCore_Value_CopySlow(state, destination, source);
}

static ZR_FORCE_INLINE void execution_sanitize_non_owning_value_no_profile(SZrTypeValue *value) {
    if (value != ZR_NULL && value->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE) {
        value->ownershipControl = ZR_NULL;
        value->ownershipWeakRef = ZR_NULL;
    }
}

static ZR_FORCE_INLINE void execution_copy_frame_staging_value_no_profile(SZrState *state,
                                                                          SZrTypeValue *destination,
                                                                          const SZrTypeValue *source) {
    SZrTypeValue sanitizedSource;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(destination != ZR_NULL);
    ZR_ASSERT(source != ZR_NULL);

    sanitizedSource = *source;
    execution_sanitize_non_owning_value_no_profile(&sanitizedSource);
    execution_prepare_frame_staging_destination_no_profile(state, destination);
    if (ZrCore_Value_TryCopyFastNoProfile(state, destination, &sanitizedSource)) {
        return;
    }

    ZrCore_Value_CopySlow(state, destination, &sanitizedSource);
}

static ZR_FORCE_INLINE void execution_copy_frame_staging_value_to_fresh_slot_no_profile(
        SZrState *state,
        SZrTypeValue *destination,
        const SZrTypeValue *source) {
    SZrTypeValue sanitizedSource;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(destination != ZR_NULL);
    ZR_ASSERT(source != ZR_NULL);

    sanitizedSource = *source;
    execution_sanitize_non_owning_value_no_profile(&sanitizedSource);
    ZrCore_Value_ResetAsNullNoProfile(destination);
    if (ZrCore_Value_TryCopyFastNoProfile(state, destination, &sanitizedSource)) {
        return;
    }

    ZrCore_Value_CopySlow(state, destination, &sanitizedSource);
}

static ZR_FORCE_INLINE void execution_copy_stack_value_allowing_overlap_no_profile(SZrState *state,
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
        execution_copy_stack_value_to_stack_fast_no_profile(state, destination, source);
        return;
    }

    snapshot = *source;
    execution_prepare_stack_destination_for_overwrite_no_profile(state, destination);
    *destination = snapshot;
}

static ZR_FORCE_INLINE void execution_reset_stack_value_to_null_fast_no_profile(SZrState *state,
                                                                                SZrTypeValue *destination) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(destination != ZR_NULL);
    execution_prepare_stack_destination_for_overwrite_no_profile(state, destination);
    ZrCore_Value_ResetAsNullNoProfile(destination);
}

static ZR_FORCE_INLINE TZrBool execution_value_is_cleanup_owner(const SZrTypeValue *value) {
    return (TZrBool)(value != ZR_NULL &&
                     (value->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_UNIQUE ||
                      value->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_SHARED ||
                      value->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_WEAK ||
                      value->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_LOANED));
}

static ZR_NO_INLINE void execution_clear_registered_owner_mirror_slow(
        SZrState *state,
        TZrStackValuePointer slotBase,
        const SZrTypeValue *physicalValue) {
    SZrTypeValue *mirror = &slotBase->value;
    if (mirror == physicalValue ||
        (physicalValue != ZR_NULL && ZrCore_Value_SlotsOverlapNoProfile(mirror, physicalValue))) {
        return;
    }

    if (execution_value_is_cleanup_owner(mirror) &&
        mirror->ownershipControl != ZR_NULL) {
        ZrCore_Ownership_ReleaseValue(state, mirror);
    } else {
        ZrCore_Value_ResetAsNullNoProfile(mirror);
    }
}

static ZR_FORCE_INLINE void execution_clear_registered_owner_mirror(
        SZrState *state,
        TZrStackValuePointer slotBase,
        const SZrTypeValue *physicalValue) {
    if (state == ZR_NULL || slotBase == ZR_NULL || slotBase->toBeClosedValueOffset == 0u) {
        return;
    }
    execution_clear_registered_owner_mirror_slow(state, slotBase, physicalValue);
}

static ZR_NO_INLINE void execution_refresh_registered_owner_mirror_slow(
        SZrState *state,
        TZrStackValuePointer slotBase,
        const SZrTypeValue *physicalValue) {
    SZrTypeValue *mirror = &slotBase->value;
    if (mirror == physicalValue ||
        (physicalValue != ZR_NULL && ZrCore_Value_SlotsOverlapNoProfile(mirror, physicalValue))) {
        return;
    }

    if (execution_value_is_cleanup_owner(physicalValue)) {
        if (physicalValue->ownershipControl != ZR_NULL) {
            ZrCore_Value_CopyNoProfile(state, mirror, physicalValue);
        } else {
            *mirror = *physicalValue;
        }
    } else {
        ZrCore_Value_ResetAsNullNoProfile(mirror);
    }
}

static ZR_FORCE_INLINE void execution_refresh_registered_owner_mirror(
        SZrState *state,
        TZrStackValuePointer slotBase,
        const SZrTypeValue *physicalValue) {
    if (state == ZR_NULL || slotBase == ZR_NULL || slotBase->toBeClosedValueOffset == 0u) {
        return;
    }
    execution_refresh_registered_owner_mirror_slow(state, slotBase, physicalValue);
}

static ZR_FORCE_INLINE TZrBool execution_packed_frame_has_owner(const SZrFunction *function,
                                                               TZrStackValuePointer frameBase) {
    TZrUInt32 kinds = ZR_OWNERSHIP_VALUE_KIND_NONE;

    for (TZrUInt32 slot = 0u; slot < function->frameSlotLayoutLength; ++slot) {
        kinds |= frameBase[slot].value.ownershipKind |
                 frameBase[function->stackSize + slot].value.ownershipKind;
    }
    return (TZrBool)(kinds != ZR_OWNERSHIP_VALUE_KIND_NONE);
}

static ZR_FORCE_INLINE void execution_drop_call_info_inline_frame_values_if_available(SZrState *state,
                                                                                      SZrCallInfo *callInfo) {
    SZrFunction *function;
    TZrStackValuePointer frameBase;

    if (state == ZR_NULL || callInfo == ZR_NULL || callInfo->functionBase.valuePointer == ZR_NULL) {
        return;
    }

    function = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callInfo);
    frameBase = callInfo->functionBase.valuePointer + 1;
    if (function == ZR_NULL ||
        function->frameSlotLayouts == ZR_NULL ||
        function->frameSlotLayoutLength == 0u) {
        return;
    }

    if (ZrCore_Function_HasDirectValueFrameSlotSummary(function) &&
        state->stackBase.valuePointer != ZR_NULL && state->stackTail.valuePointer != ZR_NULL &&
        frameBase >= state->stackBase.valuePointer && frameBase <= state->stackTail.valuePointer &&
        (TZrSize)(state->stackTail.valuePointer - frameBase) >=
                (TZrSize)function->stackSize + function->frameSlotLayoutLength) {
        /* Packed VALUE frames have no inline destructors. Retain the full
         * cleanup whenever either mirror owns a value. */
        ZR_ASSERT(ownership_owned_value_may_exist() || !execution_packed_frame_has_owner(function, frameBase));
        if (!ownership_owned_value_may_exist() || !execution_packed_frame_has_owner(function, frameBase)) return;
    }

    (void)ZrCore_Function_DropInlineFrameValues(state,
                                                function,
                                                frameBase,
                                                ZrCore_Function_ResolvePrototypeFrameTypeLayout,
                                                state);
}

static ZR_FORCE_INLINE void execution_assign_stack_value_to_stack_fast_no_profile(SZrState *state,
                                                                                  SZrTypeValue *destination,
                                                                                  SZrTypeValue *source) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(destination != ZR_NULL);
    ZR_ASSERT(source != ZR_NULL);

    if (destination == source) {
        return;
    }

    /*
     * SET_STACK materializes expression results into their destination slots.
     * Ownership-wrapped temporaries such as share(value) must transfer their
     * wrapper into the destination slot instead of leaving an extra temp
     * owner alive until frame teardown.
     */
    ZrCore_Value_AssignMaterializedStackValueNoProfile(state, destination, source);
}

static ZR_FORCE_INLINE SZrTypeValue *execution_get_call_return_destination_value_slot(
        SZrState *state,
        SZrCallInfo *callInfo,
        TZrStackValuePointer destination) {
    SZrCallInfo *callerCallInfo;
    SZrFunction *callerFunction;
    TZrStackValuePointer callerFrameBase;
    TZrMemoryOffset destinationStackSlot;
    const SZrFunctionFrameSlotLayout *slotLayout;
    SZrStackFramePlace place;

    if (state == ZR_NULL || callInfo == ZR_NULL || destination == ZR_NULL ||
        callInfo->previous == ZR_NULL) {
        return destination != ZR_NULL ? ZrCore_Stack_GetValueNoProfile(destination) : ZR_NULL;
    }

    callerCallInfo = callInfo->previous;
    callerFrameBase = callerCallInfo->functionBase.valuePointer != ZR_NULL
                              ? callerCallInfo->functionBase.valuePointer + 1
                              : ZR_NULL;
    callerFunction = ZrCore_Closure_GetMetadataFunctionFromCallInfo(state, callerCallInfo);
    if (callerFrameBase == ZR_NULL || callerFunction == ZR_NULL ||
        callerFunction->frameSlotLayouts == ZR_NULL ||
        callerFunction->frameSlotLayoutLength == 0u ||
        destination < callerFrameBase) {
        return ZrCore_Stack_GetValueNoProfile(destination);
    }

    destinationStackSlot = destination - callerFrameBase;
    if (destinationStackSlot < 0 || destinationStackSlot > UINT32_MAX) {
        return ZrCore_Stack_GetValueNoProfile(destination);
    }

    if (ZrCore_Function_HasDirectValueFrameSlotSummary(callerFunction) &&
        (TZrSize)destinationStackSlot < callerFunction->frameSlotLayoutLength) {
        return &callerFrameBase[callerFunction->stackSize + destinationStackSlot].value;
    }

    slotLayout = ZrCore_Function_FindFrameSlotLayout(callerFunction, (TZrUInt32)destinationStackSlot);
    if (slotLayout == ZR_NULL ||
        slotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
        slotLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue) ||
        !ZrCore_Function_MakeFrameSlotPlace(state,
                                            callerFunction,
                                            callerFrameBase,
                                            (TZrUInt32)destinationStackSlot,
                                            &place)) {
        return ZrCore_Stack_GetValueNoProfile(destination);
    }

    return (SZrTypeValue *)place.address;
}

/* One plain result between two packed frames. Such frames have no inline structs to copy back or to store to, and
 * a plain value is stored by its bits, so it goes to the caller's dense slot and frame slot. Returns false, with
 * nothing changed, when the complete return is needed. */
static ZR_FORCE_INLINE TZrBool execution_try_post_call_plain_packed_result(SZrState *state,
                                                                           SZrCallInfo *callInfo,
                                                                           const SZrTypeValue *value) {
    SZrCallInfo *caller = callInfo->previous;
    const SZrFunction *callerFunction;
    TZrStackValuePointer callerBase;
    TZrStackValuePointer destination;
    TZrStackValuePointer storageTop;
    TZrStackValuePointer frameSlot;
    TZrUInt32 storageCountPlusOne;

    if (!ZrCore_Function_HasDirectValueFrameSlotSummary(callInfo->metadataFunction) || caller == ZR_NULL ||
        !ZR_CALL_INFO_IS_VM(caller) || caller->functionBase.valuePointer == ZR_NULL ||
        !(function_precall_value_is_plain_scalar(value) || function_precall_value_is_plain_reference(value))) {
        return ZR_FALSE;
    }
    callerFunction = caller->metadataFunction;
    storageCountPlusOne = ZrCore_CallInfo_GetFrameStorageSlotCountPlusOne(caller);
    if (!ZrCore_Function_HasDirectValueFrameSlotSummary(callerFunction) || storageCountPlusOne == 0u) {
        return ZR_FALSE;
    }
    callerBase = caller->functionBase.valuePointer + 1;
    destination = callInfo->hasReturnDestination ? callInfo->returnDestination : callInfo->functionBase.valuePointer;
    if (destination < callerBase || destination >= callerBase + callerFunction->frameSlotLayoutLength) {
        return ZR_FALSE;
    }
    frameSlot = destination + callerFunction->stackSize;
    if (destination->value.ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||
        frameSlot->value.ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE) {
        return ZR_FALSE;
    }

    destination->value = *value;
    execution_drop_call_info_inline_frame_values_if_available(state, callInfo);
    frameSlot->value = destination->value;
    storageTop = callerBase + storageCountPlusOne - 1u;
    state->stackTop.valuePointer = storageTop > destination + 1 ? storageTop : destination + 1;
    state->callInfoList = caller;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE void execution_post_call_single_result_resolved_source_fast(
        SZrState *state,
        SZrCallInfo *callInfo,
        TZrStackValuePointer returnSource,
        const SZrTypeValue *returnSourceValue) {
    TZrStackValuePointer destination;
    TZrStackValuePointer previousFrameStorageTop;
    SZrTypeValue *destinationValue;
    SZrTypeValue *destinationFrameValue;
    TZrBool copiedInlineReturn = ZR_FALSE;
    TZrBool frameOverlapsStack = ZR_FALSE;
    SZrTypeValue materializedValue;
    TZrSize rootDepth = state->temporaryRootLength;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(callInfo != ZR_NULL);
    ZR_ASSERT(state->debugHookSignal == 0u);
    ZR_ASSERT(callInfo->expectedReturnCount == 1u);
    ZR_ASSERT(callInfo->callStatus == ZR_CALL_STATUS_NONE);

    if (ZR_LIKELY(execution_try_post_call_plain_packed_result(state, callInfo, returnSourceValue))) {
        return;
    }
    destination = callInfo->hasReturnDestination ? callInfo->returnDestination : callInfo->functionBase.valuePointer;
    ZR_ASSERT(destination != ZR_NULL);
    previousFrameStorageTop = ZrCore_Function_GetCallInfoFrameStorageTop(state, callInfo->previous);

    destinationValue = ZrCore_Stack_GetValueNoProfile(destination);
    destinationFrameValue = execution_get_call_return_destination_value_slot(state, callInfo, destination);
    frameOverlapsStack = (TZrBool)(destinationFrameValue != ZR_NULL &&
                                   destinationFrameValue != destinationValue &&
                                   ZrCore_Value_SlotsOverlapNoProfile(destinationFrameValue, destinationValue));
    TZrBool plainPackedReturn = (TZrBool)(
            ZrCore_Function_HasDirectValueFrameSlotSummary(callInfo->metadataFunction) &&
            function_precall_value_is_plain_scalar(returnSourceValue));
    if (!plainPackedReturn) {
        (void)ZrCore_Function_TryCopyInlineReceiverParameterBack(state, callInfo);
        ZrCore_Function_TryCopyInlineConstructorReceiverBack(state, callInfo);
        if (returnSource != ZR_NULL) {
            copiedInlineReturn = ZrCore_Function_TryCopyInlineFrameReturnValue(
                    state, callInfo, returnSource, destination,
                    ZrCore_Function_ResolvePrototypeFrameTypeLayout, state);
            if (!copiedInlineReturn) {
                returnSourceValue = function_get_frame_return_source_value(
                        state, callInfo, returnSource, destination, &materializedValue);
            }
        }
    }
    if (returnSource == ZR_NULL || returnSourceValue == ZR_NULL) {
        ZrCore_Value_ResetAsNullNoProfile(destinationValue);
    } else if (!copiedInlineReturn && returnSource != destination) {
        TZrBool copiedObjectInline = !plainPackedReturn && ZrCore_Function_TryCopyObjectReturnValueToInlineDestination(
                state, callInfo, destination, returnSourceValue);
        if (copiedObjectInline) {
            if (!frameOverlapsStack) {
                execution_copy_stack_value_to_stack_fast_no_profile(
                        state,
                        destinationValue,
                        returnSourceValue);
            }
        } else if (frameOverlapsStack && destinationFrameValue != ZR_NULL) {
            execution_copy_stack_value_allowing_overlap_no_profile(
                    state,
                    destinationFrameValue,
                    returnSourceValue);
        } else {
            execution_copy_stack_value_to_stack_fast_no_profile(
                    state,
                    destinationValue,
                    returnSourceValue);
        }
    }
    execution_drop_call_info_inline_frame_values_if_available(state, callInfo);
    if (returnSource == ZR_NULL || returnSourceValue == ZR_NULL) {
        if (destinationFrameValue != ZR_NULL && destinationFrameValue != destinationValue) {
            ZrCore_Value_ResetAsNullNoProfile(destinationFrameValue);
        }
    } else if (!copiedInlineReturn) {
        if (destinationFrameValue != ZR_NULL && destinationFrameValue != destinationValue && !frameOverlapsStack) {
            ZrCore_Value_AssignMaterializedStackValueNoProfile(
                    state,
                    destinationFrameValue,
                    destinationValue);
        }
    }

    state->stackTop.valuePointer = previousFrameStorageTop != ZR_NULL &&
                                    previousFrameStorageTop > destination + 1
                                            ? previousFrameStorageTop
                                            : destination + 1;
    state->callInfoList = callInfo->previous;
    ZrCore_Gc_TemporaryRootsRestore(state, rootDepth);
}

static ZR_FORCE_INLINE void execution_prepare_destination_for_direct_store_no_profile(SZrState *state,
                                                                                      SZrTypeValue *destination) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(destination != ZR_NULL);

    execution_prepare_stack_destination_for_overwrite_no_profile(state, destination);
}

static ZR_FORCE_INLINE TZrBool execution_frame_slot_is_inline_struct_destination(const SZrFunction *function,
                                                                                 TZrUInt32 stackSlot) {
    const SZrFunctionFrameSlotLayout *slotLayout;

    if (function == ZR_NULL ||
        function->frameSlotLayouts == ZR_NULL ||
        function->frameSlotLayoutLength == 0u) {
        return ZR_FALSE;
    }

    slotLayout = ZrCore_Function_FindFrameSlotLayout(function, stackSlot);
    return (TZrBool)(slotLayout != ZR_NULL &&
                     slotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT);
}

static ZR_FORCE_INLINE TZrBool execution_store_result_to_inline_struct_destination_if_needed(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 stackSlot,
        const SZrTypeValue *source) {
    if (!execution_frame_slot_is_inline_struct_destination(function, stackSlot)) {
        return ZR_FALSE;
    }

    return ZrCore_Function_CopyObjectValueToFrameSlotInline(state, function, frameBase, stackSlot, source);
}

static ZR_FORCE_INLINE void execution_store_member_result_to_inline_struct_destination_if_needed(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 stackSlot,
        SZrTypeValue *destination) {
    /* Scalar reads skip layout lookup. A callable OBJECT can occupy the same
     * slot as its later struct result; retain it if the inline copy declines. */
    if (destination->type == ZR_VALUE_TYPE_OBJECT &&
        stackSlot != ZR_INSTRUCTION_USE_RET_FLAG &&
        execution_frame_slot_is_inline_struct_destination(function, stackSlot) &&
        ZrCore_Function_CopyObjectValueToFrameSlotInline(state, function, frameBase, stackSlot, destination)) {
        ZrCore_Value_ResetAsNull(destination);
    }
}

static ZR_FORCE_INLINE void execution_store_or_copy_result_to_frame_slot(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 stackSlot,
        const SZrTypeValue *source,
        SZrProfileRuntime *profileRuntime,
        TZrBool recordHelpers) {
    if (execution_store_result_to_inline_struct_destination_if_needed(state, function, frameBase, stackSlot, source)) {
        return;
    }

    execution_copy_value_fast(
            state,
            execution_inline_frame_get_value_slot(state, function, frameBase, stackSlot),
            source,
            profileRuntime,
            recordHelpers);
}

static ZR_NO_INLINE TZrBool execution_frame_value_slot_allows_plain_metadata_overwrite(
        SZrState *state,
        const SZrFunction *function,
        TZrStackValuePointer frameBase,
        SZrTypeValue *destination) {
    if (destination == ZR_NULL) {
        return ZR_FALSE;
    }
    if (function == ZR_NULL ||
        function->frameSlotLayouts == ZR_NULL ||
        function->frameSlotLayoutLength == 0u ||
        frameBase == ZR_NULL) {
        return ZR_TRUE;
    }

    for (TZrUInt32 index = 0u; index < function->frameSlotLayoutLength; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout = &function->frameSlotLayouts[index];
        SZrStackFramePlace place;

        if (slotLayout->slotKind != (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_VALUE ||
            slotLayout->byteSize < (TZrUInt32)sizeof(SZrTypeValue) ||
            !ZrCore_Function_MakeFrameSlotPlace(state, function, frameBase, slotLayout->stackSlot, &place)) {
            continue;
        }
        if ((SZrTypeValue *)place.address == destination) {
            return ZR_TRUE;
        }
    }

    for (TZrUInt32 stackSlot = 0u; stackSlot < function->stackSize; stackSlot++) {
        TZrStackValuePointer physicalSlot = frameBase + stackSlot;
        if (&physicalSlot->value != destination) {
            continue;
        }
        return (TZrBool)!ZrCore_Function_FrameStackSlotIntersectsInlineStruct(function, frameBase, physicalSlot);
    }

    return ZR_FALSE;
}

static ZR_FORCE_INLINE void execution_prepare_frame_staging_destination_no_profile(SZrState *state,
                                                                                   SZrTypeValue *destination) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(destination != ZR_NULL);

    if (destination->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE) {
        ZrCore_Ownership_ReleaseValue(state, destination);
        return;
    }

    /*
     * Frame-layout call staging overwrites dense stack mirrors that may overlap
     * previously used inline-frame byte storage. Such slots are not live
     * ownership roots for the new call window, so normalize stale metadata
     * before copying the staged value in.
     */
    ZrCore_Value_ResetAsNullNoProfile(destination);
}

static ZR_FORCE_INLINE void execution_push_closure_to_effective_destination_no_profile(
        SZrState *state,
        SZrFunction *function,
        SZrClosureValue **parentClosureValues,
        TZrStackValuePointer base,
        TZrStackValuePointer physicalDestination,
        SZrTypeValue *destination) {
    SZrTypeValue *physicalValue;

    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(function != ZR_NULL);
    ZR_ASSERT(base != ZR_NULL);
    ZR_ASSERT(physicalDestination != ZR_NULL);
    ZR_ASSERT(destination != ZR_NULL);

    execution_prepare_destination_for_direct_store_no_profile(state, destination);
    ZrCore_Closure_PushToStack(state, function, parentClosureValues, base, physicalDestination);
    physicalValue = ZrCore_Stack_GetValueNoProfile(physicalDestination);
    physicalValue->type = ZR_VALUE_TYPE_CLOSURE;
    physicalValue->isGarbageCollectable = ZR_TRUE;
    physicalValue->isNative = ZR_FALSE;

    if (destination != physicalValue) {
        if (ZrCore_Value_SlotsOverlapNoProfile(destination, physicalValue)) {
            SZrTypeValue snapshot = *physicalValue;
            *destination = snapshot;
        } else {
            execution_copy_stack_value_to_stack_fast_no_profile(state, destination, physicalValue);
            execution_reset_stack_value_to_null_fast_no_profile(state, physicalValue);
        }
    }
}

static ZR_FORCE_INLINE void execution_store_vm_function_value_no_profile(SZrTypeValue *destination,
                                                                         SZrFunction *function) {
    ZR_ASSERT(destination != ZR_NULL);
    ZR_ASSERT(function != ZR_NULL);

    destination->type = ZR_VALUE_TYPE_FUNCTION;
    destination->value.object = ZR_CAST_RAW_OBJECT_AS_SUPER(function);
    destination->isGarbageCollectable = ZR_TRUE;
    destination->isNative = ZR_FALSE;
    destination->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;
    destination->ownershipControl = ZR_NULL;
    destination->ownershipWeakRef = ZR_NULL;
}

static ZR_FORCE_INLINE void execution_copy_value_fast(SZrState *state,
                                                      SZrTypeValue *destination,
                                                      const SZrTypeValue *source,
                                                      SZrProfileRuntime *profileRuntime,
                                                      TZrBool recordHelpers) {
    if (ZR_UNLIKELY(recordHelpers)) {
        profileRuntime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
    }

    if (destination == source) {
        return;
    }

    /*
     * This helper only serves interpreter stack/ret destinations, so it does
     * not need the conservative object-field barrier constraints of the generic
     * value copy fast path.
     */
    execution_prepare_stack_destination_for_overwrite_no_profile(state, destination);
    if (ZR_LIKELY(execution_can_copy_stack_value_by_bits(destination, source))) {
        *destination = *source;
        return;
    }

    ZrCore_Value_CopySlow(state, destination, source);
}

static ZR_FORCE_INLINE SZrTypeValue *execution_stack_get_value_fast(SZrTypeValueOnStack *valueOnStack,
                                                                    SZrProfileRuntime *profileRuntime,
                                                                    TZrBool recordHelpers) {
    if (ZR_UNLIKELY(recordHelpers)) {
        profileRuntime->helperCounts[ZR_PROFILE_HELPER_STACK_GET_VALUE]++;
    }
    return ZrCore_Stack_GetValueNoProfile(valueOnStack);
}

static ZR_FORCE_INLINE SZrClosure *execution_get_current_vm_closure_no_profile(SZrState *state,
                                                                               TZrStackValuePointer base) {
    SZrTypeValue *callableValue = ZrCore_Stack_GetValueNoProfile(base - 1);
    return callableValue != ZR_NULL ? ZR_CAST_VM_CLOSURE(state, callableValue->value.object) : ZR_NULL;
}

static ZR_FORCE_INLINE SZrTypeValue *execution_get_closure_value_no_profile(SZrClosureValue *closureValue) {
    if (closureValue == ZR_NULL) {
        return ZR_NULL;
    }

    if (ZrCore_ClosureValue_IsClosed(closureValue)) {
        return &closureValue->link.closedValue;
    }

    return ZrCore_Stack_GetValueNoProfile(closureValue->value.valuePointer);
}

static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_known_vm_fast(SZrState *state,
                                                                     TZrStackValuePointer stackPointer,
                                                                     SZrTypeValue *callableValue,
                                                                     TZrSize argumentsCount,
                                                                     TZrSize resultCount,
                                                                     TZrStackValuePointer returnDestination,
                                                                     SZrProfileRuntime *profileRuntime,
                                                                     TZrBool recordHelpers) {
    SZrFunction *resolvedFunction = ZR_NULL;

    if (ZR_UNLIKELY(recordHelpers)) {
        profileRuntime->helperCounts[ZR_PROFILE_HELPER_PRECALL]++;
    }

    if (callableValue != ZR_NULL && !callableValue->isNative) {
        resolvedFunction = execution_try_resolve_stateless_vm_function_value_fast(state, callableValue);
        if (resolvedFunction == ZR_NULL) {
            resolvedFunction = execution_try_resolve_vm_metadata_function_fast(state, callableValue, ZR_NULL);
            if (callableValue->type == ZR_VALUE_TYPE_FUNCTION &&
                (resolvedFunction == ZR_NULL || resolvedFunction->closureValueLength != 0)) {
                resolvedFunction = ZR_NULL;
            }
        }
    }

    if (ZR_LIKELY(resolvedFunction != ZR_NULL)) {
        return execution_pre_call_prepared_resolved_vm_fast(
                state,
                stackPointer,
                resolvedFunction,
                argumentsCount,
                resultCount,
                returnDestination);
    }

    return ZrCore_Function_PreCallKnownVmValue(state, stackPointer, callableValue, resultCount, returnDestination);
}

static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_known_vm_with_argument_source_fast(
        SZrState *state,
        TZrStackValuePointer stackPointer,
        SZrTypeValue *callableValue,
        TZrSize argumentsCount,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination,
        TZrStackValuePointer argumentSourceFrameBase,
        TZrUInt32 argumentSourceStartSlot,
        SZrProfileRuntime *profileRuntime,
        TZrBool recordHelpers) {
    SZrFunction *resolvedFunction = ZR_NULL;

    if (argumentSourceFrameBase == ZR_NULL) {
        return execution_pre_call_known_vm_fast(state,
                                                stackPointer,
                                                callableValue,
                                                argumentsCount,
                                                resultCount,
                                                returnDestination,
                                                profileRuntime,
                                                recordHelpers);
    }

    if (ZR_UNLIKELY(recordHelpers)) {
        profileRuntime->helperCounts[ZR_PROFILE_HELPER_PRECALL]++;
    }

    if (callableValue != ZR_NULL && !callableValue->isNative) {
        resolvedFunction = execution_try_resolve_stateless_vm_function_value_fast(state, callableValue);
        if (resolvedFunction == ZR_NULL) {
            resolvedFunction = execution_try_resolve_vm_metadata_function_fast(state, callableValue, ZR_NULL);
            if (callableValue->type == ZR_VALUE_TYPE_FUNCTION &&
                (resolvedFunction == ZR_NULL || resolvedFunction->closureValueLength != 0)) {
                resolvedFunction = ZR_NULL;
            }
        }
    }

    if (ZR_LIKELY(resolvedFunction != ZR_NULL)) {
        return execution_pre_call_prepared_resolved_vm_with_argument_source_fast(state,
                                                                                stackPointer,
                                                                                resolvedFunction,
                                                                                argumentsCount,
                                                                                resultCount,
                                                                                returnDestination,
                                                                                argumentSourceFrameBase,
                                                                                argumentSourceStartSlot);
    }

    return ZrCore_Function_PreCallKnownVmValueWithArgumentSource(state,
                                                                 stackPointer,
                                                                 callableValue,
                                                                 resultCount,
                                                                 returnDestination,
                                                                 argumentSourceFrameBase,
                                                                 argumentSourceStartSlot);
}

static ZR_FORCE_INLINE void execution_store_resolved_vm_function_value_fast(SZrState *state,
                                                                            SZrTypeValue *destination,
                                                                            SZrFunction *function) {
    if (state == ZR_NULL || destination == ZR_NULL || function == ZR_NULL) {
        return;
    }

    execution_prepare_destination_for_direct_store_no_profile(state, destination);
    execution_store_vm_function_value_no_profile(destination, function);
}

static ZR_FORCE_INLINE TZrBool execution_call_window_value_is_callable(const SZrTypeValue *value) {
    return (TZrBool)(value != ZR_NULL &&
                     (value->type == ZR_VALUE_TYPE_FUNCTION ||
                      value->type == ZR_VALUE_TYPE_CLOSURE ||
                      value->type == ZR_VALUE_TYPE_NATIVE_POINTER));
}

static ZR_FORCE_INLINE TZrBool execution_frame_slot_is_borrowed_receiver_argument(
        const SZrFunction *function,
        TZrUInt32 stackSlot) {
    const SZrFunctionFrameSlotLayout *slotLayout =
            ZrCore_Function_FindFrameSlotLayout(function, stackSlot);

    return (TZrBool)(slotLayout != ZR_NULL &&
                     (slotLayout->reserved0 &
                      (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
                       ZR_FUNCTION_FRAME_SLOT_FLAG_INLINE_RECEIVER_ARGUMENT)) ==
                             (ZR_FUNCTION_FRAME_SLOT_FLAG_ALIAS |
                              ZR_FUNCTION_FRAME_SLOT_FLAG_INLINE_RECEIVER_ARGUMENT));
}

static ZR_FORCE_INLINE void execution_snapshot_frame_call_values(
        SZrState *state, SZrFunction *function, TZrStackValuePointer frameBase,
        TZrUInt32 functionSlot, TZrSize valueCount, SZrTypeValue *snapshot) {
    for (TZrSize offset = 0u; offset < valueCount; offset++) {
        TZrUInt32 logicalSlot = functionSlot + (TZrUInt32)offset;
        SZrTypeValue *denseSource = ZrCore_Stack_GetValueNoProfile(frameBase + logicalSlot);
        SZrTypeValue *layoutSource = execution_inline_frame_get_value_slot(state, function, frameBase, logicalSlot);

        ZrCore_Value_ResetAsNullNoProfile(&snapshot[offset]);
        if (execution_frame_slot_is_borrowed_receiver_argument(
                    function, logicalSlot)) {
            continue;
        }
        /* A callable may have been installed directly in the dense window.
         * For arguments, get_value_slot already falls back to dense storage
         * when there is no VALUE layout. A packed null is a real argument. */
        if (offset == 0u && !execution_call_window_value_is_callable(layoutSource) &&
            execution_call_window_value_is_callable(denseSource)) {
            snapshot[offset] = *denseSource;
        } else if (layoutSource != denseSource || !ZR_VALUE_IS_TYPE_NULL(layoutSource->type) ||
                   !execution_inline_frame_try_materialize_stack_slot_value(
                           state, function, frameBase, logicalSlot, &snapshot[offset])) {
            snapshot[offset] = *layoutSource;
        }
        execution_sanitize_non_owning_value_no_profile(&snapshot[offset]);
    }
}

/* Such an argument stays in the frame of the caller while the callee runs, so a
 * tail call cannot give the frame away and runs as an ordinary call instead. */
static ZR_FORCE_INLINE TZrBool execution_tail_call_has_inline_argument(const SZrFunction *function,
                                                                       TZrUInt32 functionSlot,
                                                                       TZrSize argumentCount) {
    if (function == ZR_NULL || function->frameSlotLayouts == ZR_NULL ||
        ZrCore_Function_HasDirectValueFrameSlotSummary(function)) {
        return ZR_FALSE;
    }
    for (TZrSize index = 1u; index <= argumentCount; index++) {
        const SZrFunctionFrameSlotLayout *slotLayout =
                ZrCore_Function_FindFrameSlotLayout(function, functionSlot + (TZrUInt32)index);

        if (slotLayout != ZR_NULL &&
            slotLayout->slotKind == (TZrUInt8)ZR_FUNCTION_FRAME_SLOT_KIND_INLINE_STRUCT) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static ZR_NO_INLINE void execution_stage_frame_layout_call_values(SZrState *state,
                                                                  SZrFunction *function,
                                                                  TZrStackValuePointer frameBase,
                                                                  TZrUInt32 functionSlot,
                                                                  TZrSize parametersCount) {
    SZrTypeValue stackSnapshot[16];
    SZrTypeValue *snapshot = stackSnapshot;
    TZrSize valueCount;

    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL ||
        function->frameSlotLayouts == ZR_NULL || function->frameSlotLayoutLength == 0u) {
        return;
    }

    valueCount = parametersCount + 1u;
    if (valueCount > (sizeof(stackSnapshot) / sizeof(stackSnapshot[0]))) {
        snapshot = (SZrTypeValue *)malloc(sizeof(*snapshot) * valueCount);
        if (snapshot == ZR_NULL) {
            return;
        }
    }

    execution_snapshot_frame_call_values(state, function, frameBase, functionSlot, valueCount, snapshot);

    for (TZrSize offset = 0u; offset < valueCount; offset++) {
        SZrTypeValue *destination = &frameBase[functionSlot + (TZrUInt32)offset].value;

        /* An inline struct argument has its payload elsewhere in the frame. The
         * dense slot is what the callee sees, so it takes the boxed snapshot. */
        execution_copy_frame_staging_value_no_profile(state, destination, &snapshot[offset]);
    }

    if (snapshot != stackSnapshot) {
        free(snapshot);
    }
}

static ZR_FORCE_INLINE TZrBool execution_try_reuse_packed_tail_frame(SZrState *state,
                                                                     SZrCallInfo *callInfo,
                                                                     TZrUInt32 functionSlot,
                                                                     TZrSize parametersCount) {
    if (state->exceptionHandlerStackLength != 0u &&
        execution_has_exception_handler_for_callinfo(state, callInfo)) {
        return ZR_FALSE;
    }
    return (TZrBool)(!execution_callinfo_has_pending_close_work(state, callInfo) &&
                     function_try_reuse_packed_tail_frame(state, callInfo, functionSlot, parametersCount));
}

/* General call window. Kept apart from the packed path below, which needs no snapshot
 * buffer and serves most calls. */
static ZR_NO_INLINE TZrStackValuePointer execution_prepare_staged_call_window(
        SZrState *state,
        SZrCallInfo *callInfo,
        SZrFunction *function,
        TZrStackValuePointer *ioFrameBase,
        TZrUInt32 functionSlot,
        TZrSize valueCount,
        TZrSize allocationCount) {
    SZrTypeValue stackSnapshot[16];
    SZrTypeValue *snapshot = stackSnapshot;
    SZrFunctionStackAnchor frameBaseAnchor;
    TZrStackValuePointer frameBase = *ioFrameBase;
    TZrStackValuePointer callWindowBase;
    TZrStackValuePointer callWindow;

    if (valueCount > (sizeof(stackSnapshot) / sizeof(stackSnapshot[0]))) {
        snapshot = (SZrTypeValue *)malloc(sizeof(*snapshot) * valueCount);
        if (snapshot == ZR_NULL) {
            return ZR_NULL;
        }
    }

    execution_snapshot_frame_call_values(state, function, frameBase, functionSlot, valueCount, snapshot);

    ZrCore_Function_StackAnchorInit(state, frameBase, &frameBaseAnchor);
    callWindowBase = ZrCore_Function_GetCallInfoFrameStorageTop(state, callInfo);
    if (callWindowBase == ZR_NULL || callWindowBase < state->stackTop.valuePointer) {
        callWindowBase = state->stackTop.valuePointer;
    }
    callWindow = ZrCore_Function_CheckStackAndGc(
            state,
            allocationCount,
            callWindowBase);
    frameBase = ZrCore_Function_StackAnchorRestore(state, &frameBaseAnchor);
    *ioFrameBase = frameBase;
    if (callWindow == ZR_NULL) {
        if (snapshot != stackSnapshot) {
            free(snapshot);
        }
        return ZR_NULL;
    }

    for (TZrSize offset = 0u; offset < valueCount; offset++) {
        execution_copy_frame_staging_value_to_fresh_slot_no_profile(state, &callWindow[offset].value, &snapshot[offset]);
    }
    for (TZrSize offset = valueCount; offset < allocationCount; offset++) {
        ZrCore_Value_ResetAsNullNoProfile(&callWindow[offset].value);
    }

    if (snapshot != stackSnapshot) {
        free(snapshot);
    }
    return callWindow;
}

static ZR_FORCE_INLINE TZrStackValuePointer execution_stage_frame_layout_call_window(
        SZrState *state,
        SZrCallInfo *callInfo,
        SZrFunction *function,
        TZrStackValuePointer *ioFrameBase,
        TZrUInt32 functionSlot,
        TZrSize parametersCount,
        TZrSize extraSlotCount) {
    SZrFunctionStackAnchor frameBaseAnchor;
    TZrStackValuePointer frameBase;
    TZrStackValuePointer callWindowBase;
    TZrStackValuePointer callWindow;
    TZrSize valueCount;
    TZrSize allocationCount;

    if (state == ZR_NULL || callInfo == ZR_NULL || function == ZR_NULL ||
        ioFrameBase == ZR_NULL || *ioFrameBase == ZR_NULL) {
        return ZR_NULL;
    }

    frameBase = *ioFrameBase;
    valueCount = parametersCount + 1u;
    allocationCount = valueCount + extraSlotCount;
    if (allocationCount < valueCount) {
        return ZR_NULL;
    }
    if (ZrCore_Function_HasDirectValueFrameSlotSummary(function) &&
        functionSlot < function->frameSlotLayoutLength &&
        valueCount <= function->frameSlotLayoutLength - functionSlot) {
        TZrStackValuePointer source = frameBase + function->stackSize + functionSlot;
        TZrSize offset = 0u;
        if (execution_call_window_value_is_callable(&source[0].value) &&
            source[0].value.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE &&
            source[0].value.ownershipControl == ZR_NULL && source[0].value.ownershipWeakRef == ZR_NULL) {
            for (offset = 1u; offset < valueCount; ++offset) {
                if (!function_precall_value_is_plain_scalar(&source[offset].value) &&
                    !function_precall_value_is_plain_reference(&source[offset].value)) break;
            }
        }
        if (offset == valueCount) {
            /* Stack growth can relocate the source; read it only afterwards.
             * This helper does not collect, and the frame roots the callable. */
            ZrCore_Function_StackAnchorInit(state, frameBase, &frameBaseAnchor);
            callWindowBase = ZrCore_Function_GetCallInfoFrameStorageTop(state, callInfo);
            if (callWindowBase == ZR_NULL || callWindowBase < state->stackTop.valuePointer)
                callWindowBase = state->stackTop.valuePointer;
            callWindow = ZrCore_Function_CheckStackAndGc(state, allocationCount, callWindowBase);
            frameBase = ZrCore_Function_StackAnchorRestore(state, &frameBaseAnchor);
            *ioFrameBase = frameBase;
            if (callWindow == ZR_NULL) return ZR_NULL;
            source = frameBase + function->stackSize + functionSlot;
            for (offset = 0u; offset < valueCount; ++offset)
                callWindow[offset].value = source[offset].value;
            for (; offset < allocationCount; ++offset)
                ZrCore_Value_ResetAsNullNoProfile(&callWindow[offset].value);
            return callWindow;
        }
    }
    return execution_prepare_staged_call_window(
            state, callInfo, function, ioFrameBase, functionSlot, valueCount, allocationCount);
}

static ZR_NO_INLINE TZrStackValuePointer execution_prepare_frame_layout_call_window_with_extra(
        SZrState *state,
        SZrCallInfo *callInfo,
        SZrFunction *function,
        TZrStackValuePointer *ioFrameBase,
        TZrUInt32 functionSlot,
        TZrSize parametersCount,
        TZrSize extraSlotCount) {
    return execution_stage_frame_layout_call_window(
            state, callInfo, function, ioFrameBase, functionSlot, parametersCount, extraSlotCount);
}

static ZR_FORCE_INLINE TZrStackValuePointer execution_prepare_frame_layout_call_window(
        SZrState *state,
        SZrCallInfo *callInfo,
        SZrFunction *function,
        TZrStackValuePointer *ioFrameBase,
        TZrUInt32 functionSlot,
        TZrSize parametersCount) {
    return execution_prepare_frame_layout_call_window_with_extra(
            state,
            callInfo,
            function,
            ioFrameBase,
            functionSlot,
            parametersCount,
            0u);
}

static ZR_NO_INLINE void execution_release_frame_layout_call_argument_owners(
        SZrState *state,
        SZrFunction *function,
        TZrStackValuePointer frameBase,
        TZrUInt32 argumentStartSlot,
        TZrSize argumentCount) {
    if (state == ZR_NULL || function == ZR_NULL || frameBase == ZR_NULL) {
        return;
    }

    for (TZrSize index = 0u; index < argumentCount; index++) {
        TZrUInt32 stackSlot;
        SZrTypeValue *byteValue;
        SZrTypeValue *denseValue;

        if (index > UINT32_MAX || argumentStartSlot > UINT32_MAX - (TZrUInt32)index) {
            return;
        }
        stackSlot = argumentStartSlot + (TZrUInt32)index;
        byteValue = execution_inline_frame_get_value_slot(state, function, frameBase, stackSlot);
        denseValue = ZrCore_Stack_GetValueNoProfile(frameBase + stackSlot);

        if (byteValue != ZR_NULL &&
            (byteValue->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_SHARED ||
             byteValue->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_WEAK)) {
            ZrCore_Ownership_ReleaseValue(state, byteValue);
        }
        if (denseValue != ZR_NULL && denseValue != byteValue &&
            (byteValue == ZR_NULL || !ZrCore_Value_SlotsOverlapNoProfile(byteValue, denseValue)) &&
            (denseValue->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_SHARED ||
             denseValue->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_WEAK)) {
            ZrCore_Ownership_ReleaseValue(state, denseValue);
        }
    }
}

static ZR_NO_INLINE TZrStackValuePointer execution_prepare_tail_call_fallback_window(
        SZrState *state,
        SZrCallInfo *callInfo,
        TZrStackValuePointer *ioFrameBase,
        TZrStackValuePointer sourceWindow) {
    SZrFunctionStackAnchor frameBaseAnchor;
    SZrFunctionStackAnchor sourceWindowAnchor;
    TZrStackValuePointer callWindowBase;
    TZrStackValuePointer callWindow;
    TZrSize valueCount;

    if (state == ZR_NULL || callInfo == ZR_NULL || ioFrameBase == ZR_NULL ||
        *ioFrameBase == ZR_NULL || sourceWindow == ZR_NULL ||
        sourceWindow >= state->stackTop.valuePointer) {
        return ZR_NULL;
    }

    valueCount = ZR_CAST_INT64(state->stackTop.valuePointer - sourceWindow);

    ZrCore_Function_StackAnchorInit(state, *ioFrameBase, &frameBaseAnchor);
    ZrCore_Function_StackAnchorInit(state, sourceWindow, &sourceWindowAnchor);
    callWindowBase = ZrCore_Function_GetCallInfoFrameStorageTop(state, callInfo);
    if (callWindowBase == ZR_NULL || callWindowBase < state->stackTop.valuePointer) {
        callWindowBase = state->stackTop.valuePointer;
    }

    callWindow = ZrCore_Function_CheckStackAndGc(state, valueCount, callWindowBase);
    *ioFrameBase = ZrCore_Function_StackAnchorRestore(state, &frameBaseAnchor);
    sourceWindow = ZrCore_Function_StackAnchorRestore(state, &sourceWindowAnchor);
    if (callWindow == ZR_NULL || sourceWindow == ZR_NULL) {
        return ZR_NULL;
    }

    for (TZrSize offset = 0u; offset < valueCount; offset++) {
        execution_copy_frame_staging_value_to_fresh_slot_no_profile(
                state,
                &callWindow[offset].value,
                ZrCore_Stack_GetValueNoProfile(sourceWindow + offset));
    }

    state->stackTop.valuePointer = callWindow + valueCount;
    return callWindow;
}

static ZR_NO_INLINE SZrCallInfo *execution_pre_call_frame_layout_generic_single_result(
        SZrState *state,
        SZrCallInfo *callInfo,
        SZrFunction *function,
        TZrStackValuePointer *ioFrameBase,
        TZrUInt32 functionSlot,
        TZrSize parametersCount,
        TZrUInt32 resultSlot,
        TZrStackValuePointer *outCallWindow,
        SZrProfileRuntime *profileRuntime,
        TZrBool recordHelpers) {
    TZrStackValuePointer callWindow;
    TZrStackValuePointer effectiveReturnDestination;
    SZrFunctionStackAnchor callWindowAnchor;
    SZrFunctionStackAnchor frameBaseAnchor;
    SZrCallInfo *nextCallInfo;
    SZrFunction *resolvedFunction;

    if (outCallWindow != ZR_NULL) {
        *outCallWindow = ZR_NULL;
    }
    callWindow = execution_stage_frame_layout_call_window(
            state,
            callInfo,
            function,
            ioFrameBase,
            functionSlot,
            parametersCount,
            0u);
    if (callWindow == ZR_NULL) {
        return ZR_NULL;
    }

    effectiveReturnDestination = resultSlot != ZR_INSTRUCTION_USE_RET_FLAG ? *ioFrameBase + resultSlot : ZR_NULL;
    state->stackTop.valuePointer = callWindow + parametersCount + 1u;
    resolvedFunction = execution_try_resolve_vm_metadata_function_fast(
            state, &callWindow->value, ZR_NULL);
    ZrCore_Function_StackAnchorInit(state, callWindow, &callWindowAnchor);
    ZrCore_Function_StackAnchorInit(state, *ioFrameBase, &frameBaseAnchor);
    if (resolvedFunction != ZR_NULL) {
        /* Inline arguments can have a null dense mirror. Preserve their
         * caller coordinates just as the known-VM call path does. */
        nextCallInfo = execution_pre_call_prepared_resolved_vm_with_argument_source_fast(
                state, callWindow, resolvedFunction, parametersCount, 1u,
                effectiveReturnDestination, *ioFrameBase, functionSlot + 1u);
        if (ZR_UNLIKELY(nextCallInfo == ZR_NULL)) {
            if (!state->hasCurrentException) {
                ZrCore_Debug_RunError(state, "FUNCTION_CALL: failed to bind VM arguments");
            }
            /* The stack is full. Drop the staged arguments and let the caller deliver the error. */
            for (TZrSize index = 0u; index <= parametersCount; index++) {
                callWindow = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor);
                ZrCore_Ownership_ReleaseValue(state, ZrCore_Stack_GetValueNoProfile(callWindow + index));
            }
            *ioFrameBase = ZrCore_Function_StackAnchorRestore(state, &frameBaseAnchor);
            if (outCallWindow != ZR_NULL) {
                *outCallWindow = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor);
            }
            return ZR_NULL;
        }
    } else if (callWindow->value.isNative &&
               (callWindow->value.type == ZR_VALUE_TYPE_CLOSURE ||
                callWindow->value.type == ZR_VALUE_TYPE_FUNCTION ||
                callWindow->value.type == ZR_VALUE_TYPE_NATIVE_POINTER)) {
        nextCallInfo = ZrCore_Function_PreCallKnownNativeValueWithArgumentSource(
                state, callWindow, &callWindow->value, 1u, effectiveReturnDestination,
                *ioFrameBase, functionSlot + 1u);
    } else {
        nextCallInfo = ZrCore_Function_PreCall(state, callWindow, 1u, effectiveReturnDestination);
    }
    callWindow = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor);
    *ioFrameBase = ZrCore_Function_StackAnchorRestore(state, &frameBaseAnchor);
    if (ownership_owned_value_may_exist()) {
        execution_release_frame_layout_call_argument_owners(
                state,
                function,
                *ioFrameBase,
                functionSlot + 1u,
                parametersCount);
    }
    if (outCallWindow != ZR_NULL) {
        *outCallWindow = callWindow;
    }
    /* The callee has already stored its result in the frame slot. Only a slot that holds an inline struct
     * needs the value converted, and a frame of plain value slots has none. */
    if (nextCallInfo == ZR_NULL && resultSlot != ZR_INSTRUCTION_USE_RET_FLAG &&
        (recordHelpers || !ZrCore_Function_HasDirectValueFrameSlotSummary(function))) {
        const SZrTypeValue *resultSource =
                effectiveReturnDestination != ZR_NULL
                        ? execution_inline_frame_get_value_slot(state, function, *ioFrameBase, resultSlot)
                        : ZrCore_Stack_GetValueNoProfile(callWindow);
        execution_store_or_copy_result_to_frame_slot(state,
                                                     function,
                                                     *ioFrameBase,
                                                     resultSlot,
                                                     resultSource,
                                                     profileRuntime,
                                                     recordHelpers);
    }
    return nextCallInfo;
}

/* Most call sites have no linked binding, and then callable stays as it is. */
static ZR_FORCE_INLINE void execution_prepare_known_call(SZrState *state,
                                                         SZrFunction *function,
                                                         TZrUInt32 instructionIndex,
                                                         SZrTypeValue *callable) {
    if (function->callBindingInstructionMap != ZR_NULL &&
        instructionIndex < function->callBindingInstructionMapLength &&
        function->callBindingInstructionMap[instructionIndex] != 0u) {
        ZrCore_CallBinding_PrepareKnownCall(state, function, instructionIndex, callable);
    }
}

/* callable is the value in functionSlot. A call that stays between packed frames skips the staging. */
static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_frame_layout_single_result(
        SZrState *state,
        SZrCallInfo *callInfo,
        SZrFunction *function,
        const SZrTypeValue *callable,
        TZrStackValuePointer *ioFrameBase,
        TZrUInt32 functionSlot,
        TZrSize parametersCount,
        TZrUInt32 resultSlot,
        TZrStackValuePointer *outCallWindow,
        SZrProfileRuntime *profileRuntime,
        TZrBool recordHelpers) {
    if (!recordHelpers && !callable->isNative) {
        SZrCallInfo *nextCallInfo = function_try_enter_packed_frame(
                state, callInfo, functionSlot, parametersCount,
                resultSlot != ZR_INSTRUCTION_USE_RET_FLAG ? *ioFrameBase + resultSlot : ZR_NULL);

        if (ZR_LIKELY(nextCallInfo != ZR_NULL)) {
            *outCallWindow = nextCallInfo->functionBase.valuePointer;
            return nextCallInfo;
        }
    }
    return execution_pre_call_frame_layout_generic_single_result(
            state, callInfo, function, ioFrameBase, functionSlot, parametersCount, resultSlot, outCallWindow,
            profileRuntime, recordHelpers);
}

static ZR_NO_INLINE SZrCallInfo *execution_pre_call_frame_layout_spread_single_result(
        SZrState *state,
        SZrCallInfo *callInfo,
        SZrFunction *function,
        TZrStackValuePointer *ioFrameBase,
        TZrUInt32 functionSlot,
        TZrSize prefixArgumentCount,
        TZrUInt32 resultSlot,
        TZrStackValuePointer *outCallWindow,
        SZrProfileRuntime *profileRuntime,
        TZrBool recordHelpers) {
    const TZrUInt32 spreadSlot =
            functionSlot + (TZrUInt32)prefixArgumentCount + 1u;
    SZrTypeValue *spreadValue;
    TZrSize spreadArgumentCount;
    TZrSize stagedPrefixArgumentCount = prefixArgumentCount;
    TZrSize extraSlotCount;
    TZrStackValuePointer callWindow;
    TZrStackValuePointer effectiveReturnDestination;
    SZrFunctionStackAnchor callWindowAnchor;
    SZrFunctionStackAnchor frameBaseAnchor;
    SZrCallInfo *nextCallInfo;
    TZrBool invocationStarted = ZR_FALSE;

    if (outCallWindow != ZR_NULL) {
        *outCallWindow = ZR_NULL;
    }
    spreadValue = execution_inline_frame_get_value_slot(
            state, function, *ioFrameBase, spreadSlot);
    if (!ZrCore_Function_CallSpread_TryGetArgumentCount(
                spreadValue, &spreadArgumentCount)) {
        spreadValue = ZrCore_Stack_GetValueNoProfile(*ioFrameBase + spreadSlot);
        if (!ZrCore_Function_CallSpread_TryGetArgumentCount(
                    spreadValue, &spreadArgumentCount)) {
            ZrCore_Debug_RunError(
                    state,
                    "FUNCTION_CALL_SPREAD: spread operand must be an array");
        }
    }

    extraSlotCount = spreadArgumentCount > 0u
                             ? spreadArgumentCount - 1u
                             : 0u;
    callWindow = execution_prepare_frame_layout_call_window_with_extra(
            state,
            callInfo,
            function,
            ioFrameBase,
            functionSlot,
            prefixArgumentCount + 1u,
            extraSlotCount);
    if (callWindow == ZR_NULL) {
        return ZR_NULL;
    }

    effectiveReturnDestination =
            resultSlot != ZR_INSTRUCTION_USE_RET_FLAG
                    ? *ioFrameBase + resultSlot
                    : ZR_NULL;
    ZrCore_Function_StackAnchorInit(state, *ioFrameBase, &frameBaseAnchor);
    {
        const SZrFunctionCallSiteCacheEntry *optionalEntry =
                ZrCore_Function_FindOptionalReceiverCallSite(function,
                        (TZrUInt32)(callInfo->context.context.programCounter - function->instructionsList - 1));
        if (optionalEntry != ZR_NULL) {
            TZrStackValuePointer effectiveWindow = ZrCore_Function_PrepareOptionalReceiverCall(
                    state, function, optionalEntry, callWindow);
            if (effectiveWindow == ZR_NULL) ZrCore_Debug_RunError(state, "spread member call: invalid optional receiver metadata");
            prefixArgumentCount -= (TZrSize)(effectiveWindow - callWindow);
            callWindow = effectiveWindow;
        }
    }
    ZrCore_Function_StackAnchorInit(state, callWindow, &callWindowAnchor);
    nextCallInfo = ZrCore_Function_CallSpread_PreCallPrepared(
            state,
            callWindow,
            prefixArgumentCount,
            1u,
            effectiveReturnDestination,
            &invocationStarted);
    callWindow = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor);
    *ioFrameBase = ZrCore_Function_StackAnchorRestore(state, &frameBaseAnchor);
    execution_release_frame_layout_call_argument_owners(
            state,
            function,
            *ioFrameBase,
            functionSlot + 1u,
            stagedPrefixArgumentCount + 1u);
    if (outCallWindow != ZR_NULL) {
        *outCallWindow = invocationStarted ? callWindow : ZR_NULL;
    }
    if (invocationStarted && nextCallInfo == ZR_NULL &&
        resultSlot != ZR_INSTRUCTION_USE_RET_FLAG) {
        const SZrTypeValue *resultSource =
                effectiveReturnDestination != ZR_NULL
                        ? execution_inline_frame_get_value_slot(
                                  state, function, *ioFrameBase, resultSlot)
                        : ZrCore_Stack_GetValueNoProfile(callWindow);
        execution_store_or_copy_result_to_frame_slot(
                state,
                function,
                *ioFrameBase,
                resultSlot,
                resultSource,
                profileRuntime,
                recordHelpers);
    }
    return nextCallInfo;
}

static ZR_FORCE_INLINE const SZrTypeValue *execution_effective_member_store_value(SZrState *state,
                                                                                  SZrFunction *function,
                                                                                  TZrStackValuePointer frameBase,
                                                                                  TZrUInt32 sourceSlot,
                                                                                  const SZrTypeValue *assignedValue,
                                                                                  SZrTypeValue *materializedValue) {
    if (execution_inline_frame_try_materialize_stack_slot_value(state,
                                                               function,
                                                               frameBase,
                                                               sourceSlot,
                                                               materializedValue)) {
        return materializedValue;
    }

    return assignedValue;
}

static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_prepared_resolved_vm_fast(
        SZrState *state,
        TZrStackValuePointer stackPointer,
        SZrFunction *resolvedFunction,
        TZrSize argumentsCount,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination) {
    SZrCallInfo *callInfo;

    callInfo = function_try_pre_call_prepared_resolved_vm_exact_args_steady_state_inline(
            state,
            stackPointer,
            resolvedFunction,
            argumentsCount,
            resultCount,
            returnDestination);
    if (ZR_LIKELY(callInfo != ZR_NULL)) {
        return callInfo;
    }

    return ZrCore_Function_PreCallPreparedResolvedVmFunction(state,
                                                             stackPointer,
                                                             resolvedFunction,
                                                             argumentsCount,
                                                             resultCount,
                                                             returnDestination);
}

static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_prepared_resolved_vm_with_argument_source_fast(
        SZrState *state,
        TZrStackValuePointer stackPointer,
        SZrFunction *resolvedFunction,
        TZrSize argumentsCount,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination,
        TZrStackValuePointer argumentSourceFrameBase,
        TZrUInt32 argumentSourceStartSlot) {
    if (argumentSourceFrameBase == ZR_NULL) {
        return execution_pre_call_prepared_resolved_vm_fast(state,
                                                           stackPointer,
                                                           resolvedFunction,
                                                           argumentsCount,
                                                           resultCount,
                                                           returnDestination);
    }

    return ZrCore_Function_PreCallPreparedResolvedVmFunctionWithArgumentSource(state,
                                                                               stackPointer,
                                                                               resolvedFunction,
                                                                               argumentsCount,
                                                                               resultCount,
                                                                               returnDestination,
                                                                               argumentSourceFrameBase,
                                                                               argumentSourceStartSlot);
}

static ZR_FORCE_INLINE TZrBool execution_try_resolve_known_vm_member_exact_single_slot_fast(
        SZrFunctionCallSiteCacheEntry *cacheEntry,
        const SZrTypeValue *receiverValue,
        SZrFunction **outResolvedFunction,
        TZrUInt32 *outArgumentCount) {
    SZrFunctionCallSitePicSlot *slot;
    SZrObject *receiverObject;

    if (outResolvedFunction != ZR_NULL) {
        *outResolvedFunction = ZR_NULL;
    }
    if (outArgumentCount != ZR_NULL) {
        *outArgumentCount = 0u;
    }
    if (cacheEntry == ZR_NULL || receiverValue == ZR_NULL || cacheEntry->picSlotCount != 1u || cacheEntry->argumentCount == 0u ||
        receiverValue->value.object == ZR_NULL ||
        (receiverValue->type != ZR_VALUE_TYPE_OBJECT && receiverValue->type != ZR_VALUE_TYPE_ARRAY)) {
        return ZR_FALSE;
    }

    slot = &cacheEntry->picSlots[0];
    if (slot->cachedFunction == ZR_NULL || slot->cachedReceiverObject == ZR_NULL ||
        slot->cachedOwnerPrototype == ZR_NULL || slot->cachedReceiverPrototype == ZR_NULL ||
        receiverValue->value.object != ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedReceiverObject)) {
        return ZR_FALSE;
    }

    receiverObject = slot->cachedReceiverObject;
    if (receiverObject == ZR_NULL || receiverObject->internalType == ZR_OBJECT_INTERNAL_TYPE_MODULE ||
        receiverObject->prototype != slot->cachedReceiverPrototype ||
        !execution_member_dispatch_cached_slot_versions_match(slot) ||
        slot->cachedFunction->closureValueLength != 0u) {
        return ZR_FALSE;
    }

    if (outResolvedFunction != ZR_NULL) {
        *outResolvedFunction = slot->cachedFunction;
    }
    if (outArgumentCount != ZR_NULL) {
        *outArgumentCount = cacheEntry->argumentCount;
    }
    cacheEntry->runtimeHitCount++;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_known_vm_member_fast(
        SZrState *state,
        SZrCallInfo *callerCallInfo,
        const TZrInstruction *programCounter,
        SZrFunction *currentFunction,
        TZrUInt16 cacheIndex,
        SZrFunctionCallSiteCacheEntry *cacheEntry,
        TZrStackValuePointer stackPointer,
        TZrSize resultCount,
        TZrStackValuePointer returnDestination,
        TZrStackValuePointer argumentSourceFrameBase,
        TZrUInt32 argumentSourceStartSlot,
        SZrProfileRuntime *profileRuntime,
        TZrBool recordHelpers) {
    SZrTypeValue *callableValue;
    SZrTypeValue *receiverValue;
    SZrFunction *resolvedFunction = ZR_NULL;
    TZrUInt32 cachedArgumentCount = cacheEntry != ZR_NULL ? cacheEntry->argumentCount : 0u;

    if (ZR_UNLIKELY(recordHelpers)) {
        profileRuntime->helperCounts[ZR_PROFILE_HELPER_PRECALL]++;
    }

    callableValue = ZrCore_Stack_GetValueNoProfile(stackPointer);
    receiverValue = ZrCore_Stack_GetValueNoProfile(stackPointer + 1);
    if (cacheEntry != ZR_NULL && cacheEntry->binding.contract.bindingKind != ZR_CALL_BINDING_NONE) {
        TZrBool prepared;
        if (execution_frame_slot_is_borrowed_receiver_argument(currentFunction, argumentSourceStartSlot)) {
            prepared = zr_call_binding_prepare_inline_frame_member(
                    state, callerCallInfo, cacheIndex, argumentSourceStartSlot,
                    &stackPointer, &argumentSourceFrameBase, &returnDestination, &state->lastCallBindingError);
            callableValue = ZrCore_Stack_GetValueNoProfile(stackPointer);
        } else {
            prepared = ZrCore_CallBinding_PrepareMember(state, currentFunction, cacheIndex, receiverValue,
                    callableValue, &state->lastCallBindingError);
        }
        if (!prepared) {
            ZrCore_Debug_RunError(state, "CallBinding link error: %s (token=0x%08x, instruction=%u)",
                    ZrCore_CallBinding_StatusName(state->lastCallBindingError.status),
                    state->lastCallBindingError.targetMetadataToken, state->lastCallBindingError.instructionIndex);
        }
        if (callableValue->type == ZR_VALUE_TYPE_CLOSURE) {
            return execution_pre_call_known_vm_with_argument_source_fast(state, stackPointer, callableValue,
                    cachedArgumentCount, resultCount, returnDestination, argumentSourceFrameBase,
                    argumentSourceStartSlot, profileRuntime, ZR_FALSE);
        }
        resolvedFunction = ZR_CAST(SZrFunction *, callableValue->value.object);
        return execution_pre_call_prepared_resolved_vm_with_argument_source_fast(state,
                stackPointer, resolvedFunction, cachedArgumentCount, resultCount, returnDestination,
                argumentSourceFrameBase, argumentSourceStartSlot);
    }
    if (receiverValue != ZR_NULL &&
        execution_try_resolve_known_vm_member_exact_single_slot_fast(
                cacheEntry, receiverValue, &resolvedFunction, &cachedArgumentCount) &&
        resolvedFunction != ZR_NULL) {
        /*
         * The direct member-call opcode skips materializing the bound callable via
         * GET_MEMBER_SLOT, but VM frames still rely on stackPointer[0] carrying a
         * function/closure value so frame metadata can be reconstructed on entry.
         */
        execution_store_resolved_vm_function_value_fast(state, callableValue, resolvedFunction);
        return execution_pre_call_prepared_resolved_vm_with_argument_source_fast(state,
                                                                                stackPointer,
                                                                                resolvedFunction,
                                                                                cachedArgumentCount,
                                                                                resultCount,
                                                                                returnDestination,
                                                                                argumentSourceFrameBase,
                                                                                argumentSourceStartSlot);
    }
    if (receiverValue != ZR_NULL &&
        execution_member_try_resolve_cached_known_vm_function_entry(state,
                                                                    currentFunction,
                                                                    cacheIndex,
                                                                    cacheEntry,
                                                                    receiverValue,
                                                                    &resolvedFunction,
                                                                    &cachedArgumentCount) &&
        resolvedFunction != ZR_NULL) {
        /*
         * The direct member-call opcode skips materializing the bound callable via
         * GET_MEMBER_SLOT, but VM frames still rely on stackPointer[0] carrying a
         * function/closure value so frame metadata can be reconstructed on entry.
         */
        execution_store_resolved_vm_function_value_fast(state, callableValue, resolvedFunction);
        return execution_pre_call_prepared_resolved_vm_with_argument_source_fast(state,
                                                                                stackPointer,
                                                                                resolvedFunction,
                                                                                cachedArgumentCount,
                                                                                resultCount,
                                                                                returnDestination,
                                                                                argumentSourceFrameBase,
                                                                                argumentSourceStartSlot);
    }

    if (callableValue == ZR_NULL || receiverValue == ZR_NULL ||
        !execution_member_get_cached(state, programCounter, currentFunction, cacheIndex, receiverValue, callableValue)) {
        return ZR_NULL;
    }

    return execution_pre_call_known_vm_with_argument_source_fast(state,
                                                                stackPointer,
                                                                callableValue,
                                                                cachedArgumentCount,
                                                                resultCount,
                                                                returnDestination,
                                                                argumentSourceFrameBase,
                                                                argumentSourceStartSlot,
                                                                profileRuntime,
                                                                ZR_FALSE);
}

static ZR_FORCE_INLINE SZrCallInfo *execution_pre_call_known_native_fast(SZrState *state,
                                                                         TZrStackValuePointer stackPointer,
                                                                         SZrTypeValue *callableValue,
                                                                         TZrSize resultCount,
                                                                         TZrStackValuePointer returnDestination,
                                                                         SZrProfileRuntime *profileRuntime,
                                                                         TZrBool recordHelpers) {
    if (ZR_UNLIKELY(recordHelpers)) {
        profileRuntime->helperCounts[ZR_PROFILE_HELPER_PRECALL]++;
    }
    return ZrCore_Function_PreCallKnownNativeValue(
            state,
            stackPointer,
            callableValue,
            resultCount,
            returnDestination);
}

static ZR_FORCE_INLINE TZrBool execution_string_values_equal_fast(SZrState *state,
                                                                  const SZrTypeValue *leftValue,
                                                                  const SZrTypeValue *rightValue) {
    ZR_ASSERT(state != ZR_NULL);
    ZR_ASSERT(leftValue != ZR_NULL);
    ZR_ASSERT(rightValue != ZR_NULL);
    ZR_ASSERT(leftValue->type == ZR_VALUE_TYPE_STRING);
    ZR_ASSERT(rightValue->type == ZR_VALUE_TYPE_STRING);
    ZR_ASSERT(leftValue->value.object != ZR_NULL);
    ZR_ASSERT(rightValue->value.object != ZR_NULL);
    return ZrCore_String_Equal(ZR_CAST_STRING(state, leftValue->value.object),
                               ZR_CAST_STRING(state, rightValue->value.object));
}

#define ZrCore_Value_ResetAsNull ZrCore_Value_ResetAsNullNoProfile

static ZR_FORCE_INLINE SZrRawObject *execution_refresh_forwarded_raw_object(SZrRawObject *rawObject) {
    SZrRawObject *forwardedObject;

    if (rawObject == ZR_NULL) {
        return ZR_NULL;
    }

    forwardedObject = (SZrRawObject *)rawObject->garbageCollectMark.forwardingAddress;
    return forwardedObject != ZR_NULL ? forwardedObject : rawObject;
}

static ZR_FORCE_INLINE SZrFunction *execution_refresh_forwarded_function(SZrFunction *function) {
    return function != ZR_NULL
                   ? (SZrFunction *)execution_refresh_forwarded_raw_object(ZR_CAST_RAW_OBJECT_AS_SUPER(function))
                   : ZR_NULL;
}

static ZR_FORCE_INLINE SZrClosure *execution_refresh_forwarded_closure(SZrClosure *closure) {
    return closure != ZR_NULL
                   ? (SZrClosure *)execution_refresh_forwarded_raw_object(ZR_CAST_RAW_OBJECT_AS_SUPER(closure))
                   : ZR_NULL;
}

static ZR_FORCE_INLINE SZrFunction *execution_try_resolve_stateless_vm_function_value_fast(
        SZrState *state,
        SZrTypeValue *value) {
    SZrRawObject *rawObject;
    SZrFunction *function;

    if (state == ZR_NULL || value == ZR_NULL || value->type != ZR_VALUE_TYPE_FUNCTION || value->isNative ||
        value->value.object == ZR_NULL) {
        return ZR_NULL;
    }

    rawObject = execution_refresh_forwarded_raw_object(value->value.object);
    if (rawObject == ZR_NULL || rawObject->type != ZR_RAW_OBJECT_TYPE_FUNCTION) {
        return ZR_NULL;
    }

    function = ZR_CAST_FUNCTION(state, rawObject);
    if (function == ZR_NULL || function->closureValueLength != 0u) {
        return ZR_NULL;
    }

    value->value.object = ZR_CAST_RAW_OBJECT_AS_SUPER(function);
    return function;
}

static SZrString *execution_refresh_forwarded_string(SZrString *stringValue) {
    SZrRawObject *rawObject;

    if (stringValue == ZR_NULL) {
        return ZR_NULL;
    }

    rawObject = execution_refresh_forwarded_raw_object(ZR_CAST_RAW_OBJECT_AS_SUPER(stringValue));
    if (rawObject == ZR_CAST_RAW_OBJECT_AS_SUPER(stringValue)) {
        return stringValue;
    }

    return ZR_CAST_STRING(ZR_NULL, rawObject);
}

static ZR_FORCE_INLINE SZrFunction *execution_try_resolve_vm_metadata_function_fast(SZrState *state,
                                                                                     SZrTypeValue *value,
                                                                                     SZrRawObject **outCallableObject) {
    SZrRawObject *rawObject;

    if (outCallableObject != ZR_NULL) {
        *outCallableObject = ZR_NULL;
    }

    if (state == ZR_NULL || value == ZR_NULL || value->isNative || value->value.object == ZR_NULL ||
        (value->type != ZR_VALUE_TYPE_FUNCTION && value->type != ZR_VALUE_TYPE_CLOSURE)) {
        return ZR_NULL;
    }

    rawObject = execution_refresh_forwarded_raw_object(value->value.object);
    if (rawObject == ZR_NULL) {
        return ZR_NULL;
    }

    switch (value->type) {
        case ZR_VALUE_TYPE_FUNCTION: {
            SZrFunction *function = execution_refresh_forwarded_function(ZR_CAST_FUNCTION(state, rawObject));

            if (function == ZR_NULL) {
                return ZR_NULL;
            }

            rawObject = ZR_CAST_RAW_OBJECT_AS_SUPER(function);
            value->value.object = rawObject;
            if (outCallableObject != ZR_NULL) {
                *outCallableObject = rawObject;
            }
            return function;
        }

        case ZR_VALUE_TYPE_CLOSURE: {
            SZrClosure *closure = execution_refresh_forwarded_closure(ZR_CAST_VM_CLOSURE(state, rawObject));
            SZrFunction *function;

            if (closure == ZR_NULL) {
                return ZR_NULL;
            }

            function = execution_refresh_forwarded_function(closure->function);
            if (function == ZR_NULL) {
                return ZR_NULL;
            }

            rawObject = ZR_CAST_RAW_OBJECT_AS_SUPER(closure);
            value->value.object = rawObject;
            if (outCallableObject != ZR_NULL) {
                *outCallableObject = rawObject;
            }
            return function;
        }

        default:
            return ZR_NULL;
    }
}

static SZrString *execution_resolve_function_member_symbol(SZrFunction *function, TZrUInt32 memberEntryIndex) {
    SZrString *memberSymbol;

    if (function == ZR_NULL || function->memberEntries == ZR_NULL || memberEntryIndex >= function->memberEntryLength) {
        return ZR_NULL;
    }

    memberSymbol = execution_refresh_forwarded_string(function->memberEntries[memberEntryIndex].symbol);
    function->memberEntries[memberEntryIndex].symbol = memberSymbol;
    return memberSymbol;
}

static TZrBool execution_function_member_entry_has_flag(
        const SZrFunction *function,
        TZrUInt32 memberEntryIndex,
        TZrUInt8 flag) {
    return (TZrBool)(function != ZR_NULL && function->memberEntries != ZR_NULL &&
                     memberEntryIndex < function->memberEntryLength &&
                     (function->memberEntries[memberEntryIndex].reserved0 & flag) != 0u);
}

static SZrString *execution_resolve_cached_member_symbol(SZrFunction *function,
                                                         TZrUInt16 cacheIndex,
                                                         EZrFunctionCallSiteCacheKind expectedKind) {
    const SZrFunctionCallSiteCacheEntry *cacheEntry = execution_get_callsite_cache_entry(function, cacheIndex, expectedKind);

    if (cacheEntry == ZR_NULL) {
        return ZR_NULL;
    }

    return execution_resolve_function_member_symbol(function, cacheEntry->memberEntryIndex);
}

static ZR_FORCE_INLINE SZrFunctionCallSiteCacheEntry *execution_member_get_cache_entry_dispatch_fast(
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        EZrFunctionCallSiteCacheKind expectedKind) {
    SZrFunctionCallSiteCacheEntry *entry;

    if (ZR_UNLIKELY(
                function == ZR_NULL || function->callSiteCaches == ZR_NULL ||
                cacheIndex >= function->callSiteCacheLength)) {
        ZrCore_Profile_RecordSlowPathCurrent(ZR_PROFILE_SLOWPATH_CALLSITE_CACHE_MISS);
        return ZR_NULL;
    }

    entry = &function->callSiteCaches[cacheIndex];
    if (ZR_UNLIKELY((EZrFunctionCallSiteCacheKind)entry->kind != expectedKind)) {
        ZrCore_Profile_RecordSlowPathCurrent(ZR_PROFILE_SLOWPATH_CALLSITE_CACHE_MISS);
        return ZR_NULL;
    }

    if (ZR_UNLIKELY(execution_callsite_sanitize_enabled())) {
        garbage_collector_sanitize_callsite_cache_pic(function, cacheIndex, "runtime-callsite-lookup", entry);
    }

    return entry;
}

static ZR_FORCE_INLINE SZrFunctionCallSiteCacheEntry *execution_member_try_get_single_slot_cache_entry_dispatch_fast(
        SZrFunction *function,
        TZrUInt16 cacheIndex,
        EZrFunctionCallSiteCacheKind expectedKind) {
    SZrFunctionCallSiteCacheEntry *entry;

    if (ZR_UNLIKELY(function == ZR_NULL ||
                    function->callSiteCaches == ZR_NULL ||
                    cacheIndex >= function->callSiteCacheLength ||
                    execution_callsite_sanitize_enabled())) {
        return ZR_NULL;
    }

    entry = &function->callSiteCaches[cacheIndex];
    if (ZR_UNLIKELY((EZrFunctionCallSiteCacheKind)entry->kind != expectedKind || entry->picSlotCount != 1u)) {
        return ZR_NULL;
    }

    return entry;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_dispatch_exact_receiver_pair_get_from_entry_fast(
        SZrState *state,
        SZrFunctionCallSiteCacheEntry *entry,
        const SZrTypeValue *receiver,
        SZrTypeValue *result,
        SZrProfileRuntime *runtime,
        TZrBool recordHelpers) {
    SZrFunctionCallSitePicSlot *slot;
    const SZrTypeValue *sourceValue;

    ZR_ASSERT(entry != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);

    slot = &entry->picSlots[0];
    if (slot->cachedReceiverObject == ZR_NULL ||
        receiver->value.object != ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedReceiverObject) ||
        slot->cachedReceiverPair == ZR_NULL) {
        return ZR_FALSE;
    }

    sourceValue = &slot->cachedReceiverPair->value;
    if (ZR_UNLIKELY(recordHelpers)) {
        runtime->helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]++;
        runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
    }

    if (ZR_LIKELY(execution_member_can_copy_transient_result_by_bits(state, result, sourceValue))) {
        *result = *sourceValue;
    } else {
        ZrCore_Value_CopyNoProfile(state, result, sourceValue);
    }

    entry->runtimeHitCount++;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_dispatch_same_prototype_hot_field_get_from_entry_fast(
        SZrState *state,
        SZrFunction *function,
        SZrFunctionCallSiteCacheEntry *entry,
        const SZrTypeValue *receiver,
        SZrTypeValue *result,
        SZrProfileRuntime *runtime,
        TZrBool recordHelpers) {
    SZrFunctionCallSitePicSlot *slot;
    SZrObject *receiverObject;
    SZrString *memberName;
    SZrHashKeyValuePair **hotPairSlot;
    SZrHashKeyValuePair *pair;
    const SZrTypeValue *sourceValue;

    ZR_ASSERT(entry != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);

    slot = &entry->picSlots[0];
    if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind !=
                ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD ||
        slot->cachedHotFieldKind == ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_NONE ||
        !execution_member_dispatch_cached_slot_versions_match(slot)) {
        return ZR_FALSE;
    }

    receiverObject = (SZrObject *)receiver->value.object;
    if (receiverObject == ZR_NULL || receiverObject->prototype != slot->cachedReceiverPrototype) {
        return ZR_FALSE;
    }

    memberName = execution_member_dispatch_refresh_forwarded_cached_member_name(slot);
    if (memberName == ZR_NULL) {
        return ZR_FALSE;
    }
    hotPairSlot = execution_member_dispatch_hot_field_pair_slot(
            receiverObject, (EZrFunctionCallSitePicHotFieldKind)slot->cachedHotFieldKind);
    pair = hotPairSlot != ZR_NULL
                   ? object_try_match_cached_string_pair_by_name_unchecked(state, *hotPairSlot, memberName)
                   : ZR_NULL;
    if (pair == ZR_NULL) {
        return ZR_FALSE;
    }

    execution_member_dispatch_refresh_instance_field_pic_slot(state, function, slot, receiverObject, pair);
    sourceValue = &pair->value;
    if (ZR_UNLIKELY(recordHelpers)) {
        runtime->helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]++;
        runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
    }

    if (ZR_LIKELY(execution_member_can_copy_transient_result_by_bits(state, result, sourceValue))) {
        *result = *sourceValue;
    } else {
        ZrCore_Value_CopyNoProfile(state, result, sourceValue);
    }

    entry->runtimeHitCount++;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_dispatch_same_prototype_instance_field_get_from_entry_fast(
        SZrState *state,
        SZrFunction *function,
        SZrFunctionCallSiteCacheEntry *entry,
        const SZrTypeValue *receiver,
        SZrTypeValue *result,
        SZrProfileRuntime *runtime,
        TZrBool recordHelpers) {
    SZrFunctionCallSitePicSlot *slot;
    SZrObject *receiverObject;
    SZrString *memberName;
    SZrHashKeyValuePair *pair;
    const SZrTypeValue *sourceValue;

    ZR_ASSERT(entry != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(result != ZR_NULL);

    slot = &entry->picSlots[0];
    if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind !=
                ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD ||
        !execution_member_dispatch_cached_slot_versions_match(slot)) {
        return ZR_FALSE;
    }

    receiverObject = (SZrObject *)receiver->value.object;
    if (receiverObject == ZR_NULL || receiverObject->prototype != slot->cachedReceiverPrototype) {
        return ZR_FALSE;
    }

    memberName = execution_member_dispatch_refresh_forwarded_cached_member_name(slot);
    if (memberName == ZR_NULL) {
        return ZR_FALSE;
    }
    pair = object_get_own_string_pair_by_name_cached_unchecked(state, receiverObject, memberName);
    if (pair == ZR_NULL) {
        return ZR_FALSE;
    }

    execution_member_dispatch_refresh_instance_field_pic_slot(state, function, slot, receiverObject, pair);
    sourceValue = &pair->value;
    if (ZR_UNLIKELY(recordHelpers)) {
        runtime->helperCounts[ZR_PROFILE_HELPER_GET_MEMBER]++;
        runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
    }

    if (ZR_LIKELY(execution_member_can_copy_transient_result_by_bits(state, result, sourceValue))) {
        *result = *sourceValue;
    } else {
        ZrCore_Value_CopyNoProfile(state, result, sourceValue);
    }

    entry->runtimeHitCount++;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_dispatch_exact_receiver_pair_set_from_entry_fast(
        SZrState *state,
        SZrFunctionCallSiteCacheEntry *entry,
        const SZrTypeValue *receiver,
        const SZrTypeValue *assignedValue,
        SZrProfileRuntime *runtime,
        TZrBool recordHelpers) {
    SZrFunctionCallSitePicSlot *slot;
    SZrObject *receiverObject;
    SZrTypeValue stableAssignedValue;
    const SZrTypeValue *effectiveAssignedValue = assignedValue;

    ZR_ASSERT(entry != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(assignedValue != ZR_NULL);

    slot = &entry->picSlots[0];
    if (slot->cachedReceiverObject == ZR_NULL ||
        receiver->value.object != ZR_CAST_RAW_OBJECT_AS_SUPER(slot->cachedReceiverObject) ||
        slot->cachedReceiverPair == ZR_NULL) {
        return ZR_FALSE;
    }

    if (assignedValue->isGarbageCollectable && assignedValue->value.object != ZR_NULL) {
        stableAssignedValue = *assignedValue;
        execution_member_dispatch_refresh_forwarded_assigned_value(&stableAssignedValue);
        effectiveAssignedValue = &stableAssignedValue;
    }

    receiverObject = (SZrObject *)receiver->value.object;
    if (ZR_UNLIKELY(recordHelpers)) {
        runtime->helperCounts[ZR_PROFILE_HELPER_SET_MEMBER]++;
    }

    if ((slot->cachedIsStatic & ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET) != 0u &&
        object_try_set_existing_string_pair_plain_value_assume_non_hidden_unchecked(
                state, receiverObject, slot->cachedReceiverPair, effectiveAssignedValue)) {
        if (ZR_UNLIKELY(recordHelpers)) {
            runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
        }
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }
    if (object_try_set_existing_pair_plain_value_fast_unchecked(
                state, receiverObject, slot->cachedReceiverPair, effectiveAssignedValue)) {
        if (ZR_UNLIKELY(recordHelpers)) {
            runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
        }
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }

    ZrCore_Object_SetExistingPairValueUnchecked(state, receiverObject, slot->cachedReceiverPair, effectiveAssignedValue);
    entry->runtimeHitCount++;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_dispatch_same_prototype_hot_field_set_from_entry_fast(
        SZrState *state,
        SZrFunction *function,
        SZrFunctionCallSiteCacheEntry *entry,
        const SZrTypeValue *receiver,
        const SZrTypeValue *assignedValue,
        SZrProfileRuntime *runtime,
        TZrBool recordHelpers) {
    SZrFunctionCallSitePicSlot *slot;
    SZrObject *receiverObject;
    SZrString *memberName;
    SZrHashKeyValuePair **hotPairSlot;
    SZrHashKeyValuePair *pair;
    SZrTypeValue stableAssignedValue;
    const SZrTypeValue *effectiveAssignedValue = assignedValue;

    ZR_ASSERT(entry != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(assignedValue != ZR_NULL);

    slot = &entry->picSlots[0];
    if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind !=
                ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD ||
        slot->cachedHotFieldKind == ZR_FUNCTION_CALLSITE_PIC_HOT_FIELD_NONE ||
        !execution_member_dispatch_cached_slot_versions_match(slot)) {
        return ZR_FALSE;
    }

    receiverObject = (SZrObject *)receiver->value.object;
    if (receiverObject == ZR_NULL || receiverObject->prototype != slot->cachedReceiverPrototype) {
        return ZR_FALSE;
    }

    memberName = execution_member_dispatch_refresh_forwarded_cached_member_name(slot);
    if (memberName == ZR_NULL) {
        return ZR_FALSE;
    }
    hotPairSlot = execution_member_dispatch_hot_field_pair_slot(
            receiverObject, (EZrFunctionCallSitePicHotFieldKind)slot->cachedHotFieldKind);
    pair = hotPairSlot != ZR_NULL
                   ? object_try_match_cached_string_pair_by_name_unchecked(state, *hotPairSlot, memberName)
                   : ZR_NULL;
    if (pair == ZR_NULL) {
        return ZR_FALSE;
    }

    execution_member_dispatch_refresh_instance_field_pic_slot(state, function, slot, receiverObject, pair);
    if (assignedValue->isGarbageCollectable && assignedValue->value.object != ZR_NULL) {
        stableAssignedValue = *assignedValue;
        execution_member_dispatch_refresh_forwarded_assigned_value(&stableAssignedValue);
        effectiveAssignedValue = &stableAssignedValue;
    }

    if (ZR_UNLIKELY(recordHelpers)) {
        runtime->helperCounts[ZR_PROFILE_HELPER_SET_MEMBER]++;
    }

    if ((slot->cachedIsStatic & ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET) != 0u &&
        object_try_set_existing_string_pair_plain_value_assume_non_hidden_unchecked(
                state, receiverObject, pair, effectiveAssignedValue)) {
        if (ZR_UNLIKELY(recordHelpers)) {
            runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
        }
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }
    if (object_try_set_existing_pair_plain_value_fast_unchecked(state, receiverObject, pair, effectiveAssignedValue)) {
        if (ZR_UNLIKELY(recordHelpers)) {
            runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
        }
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }

    ZrCore_Object_SetExistingPairValueAfterFastMissUnchecked(state, receiverObject, pair, effectiveAssignedValue);
    entry->runtimeHitCount++;
    return ZR_TRUE;
}

static ZR_FORCE_INLINE TZrBool execution_member_try_dispatch_same_prototype_instance_field_set_from_entry_fast(
        SZrState *state,
        SZrFunction *function,
        SZrFunctionCallSiteCacheEntry *entry,
        const SZrTypeValue *receiver,
        const SZrTypeValue *assignedValue,
        SZrProfileRuntime *runtime,
        TZrBool recordHelpers) {
    SZrFunctionCallSitePicSlot *slot;
    SZrObject *receiverObject;
    SZrString *memberName;
    SZrHashKeyValuePair *pair;
    SZrTypeValue stableAssignedValue;
    const SZrTypeValue *effectiveAssignedValue = assignedValue;

    ZR_ASSERT(entry != ZR_NULL);
    ZR_ASSERT(receiver != ZR_NULL);
    ZR_ASSERT(assignedValue != ZR_NULL);

    slot = &entry->picSlots[0];
    if ((EZrFunctionCallSitePicAccessKind)slot->cachedAccessKind !=
                ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD ||
        !execution_member_dispatch_cached_slot_versions_match(slot)) {
        return ZR_FALSE;
    }

    receiverObject = (SZrObject *)receiver->value.object;
    if (receiverObject == ZR_NULL || receiverObject->prototype != slot->cachedReceiverPrototype) {
        return ZR_FALSE;
    }

    memberName = execution_member_dispatch_refresh_forwarded_cached_member_name(slot);
    if (memberName == ZR_NULL) {
        return ZR_FALSE;
    }
    pair = object_get_own_string_pair_by_name_cached_unchecked(state, receiverObject, memberName);
    if (pair == ZR_NULL) {
        return ZR_FALSE;
    }

    execution_member_dispatch_refresh_instance_field_pic_slot(state, function, slot, receiverObject, pair);
    if (assignedValue->isGarbageCollectable && assignedValue->value.object != ZR_NULL) {
        stableAssignedValue = *assignedValue;
        execution_member_dispatch_refresh_forwarded_assigned_value(&stableAssignedValue);
        effectiveAssignedValue = &stableAssignedValue;
    }

    if (ZR_UNLIKELY(recordHelpers)) {
        runtime->helperCounts[ZR_PROFILE_HELPER_SET_MEMBER]++;
    }

    if ((slot->cachedIsStatic & ZR_FUNCTION_CALLSITE_PIC_SLOT_FLAG_NON_HIDDEN_STRING_PAIR_FAST_SET) != 0u &&
        object_try_set_existing_string_pair_plain_value_assume_non_hidden_unchecked(
                state, receiverObject, pair, effectiveAssignedValue)) {
        if (ZR_UNLIKELY(recordHelpers)) {
            runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
        }
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }
    if (object_try_set_existing_pair_plain_value_fast_unchecked(state, receiverObject, pair, effectiveAssignedValue)) {
        if (ZR_UNLIKELY(recordHelpers)) {
            runtime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;
        }
        entry->runtimeHitCount++;
        return ZR_TRUE;
    }

    ZrCore_Object_SetExistingPairValueAfterFastMissUnchecked(state, receiverObject, pair, effectiveAssignedValue);
    entry->runtimeHitCount++;
    return ZR_TRUE;
}

static inline TZrInt64 execution_integral_operand(const SZrTypeValue *v) {
    if (ZR_VALUE_IS_TYPE_BOOL(v->type)) return v->value.nativeObject.nativeBool ? 1 : 0;
    if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(v->type)) return ZrCore_Integer_FromBits(v->value.nativeObject.nativeUInt64);
    return v->value.nativeObject.nativeInt64;
}

TZrBool execution_raise_vm_runtime_error(SZrState *state,
                                                SZrCallInfo **ioCallInfo,
                                                const TZrChar *format,
                                                ...) {
    TZrChar errorBuffer[ZR_RUNTIME_ERROR_BUFFER_LENGTH];
    SZrString *errorString;
    SZrTypeValue payload;
    va_list args;
    SZrCallInfo *callInfo;

    if (state == ZR_NULL || ioCallInfo == ZR_NULL || *ioCallInfo == ZR_NULL || format == ZR_NULL) {
        return ZR_FALSE;
    }

    va_start(args, format);
    vsnprintf(errorBuffer, sizeof(errorBuffer), format, args);
    va_end(args);
    errorBuffer[sizeof(errorBuffer) - 1] = '\0';

    errorString = ZrCore_String_CreateFromNative(state, errorBuffer[0] != '\0' ? errorBuffer : "Runtime error");
    if (errorString == ZR_NULL) {
        if (!ZrCore_Exception_NormalizeStatus(state, ZR_THREAD_STATUS_EXCEPTION_ERROR)) {
            ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_EXCEPTION_ERROR);
        }
        ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_EXCEPTION_ERROR);
        ZR_ABORT();
    }

    callInfo = *ioCallInfo;
    ZrCore_Value_InitAsRawObject(state, &payload, ZR_CAST_RAW_OBJECT_AS_SUPER(errorString));
    payload.type = ZR_VALUE_TYPE_STRING;
    payload.isGarbageCollectable = ZR_TRUE;
    payload.isNative = ZR_FALSE;

    if (!ZrCore_Exception_NormalizeThrownValue(state, &payload, callInfo, ZR_THREAD_STATUS_RUNTIME_ERROR)) {
        if (!ZrCore_Exception_NormalizeStatus(state, ZR_THREAD_STATUS_EXCEPTION_ERROR)) {
            ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_EXCEPTION_ERROR);
        }
        ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_EXCEPTION_ERROR);
        ZR_ABORT();
    }

    execution_clear_pending_control(state);
    if (execution_unwind_exception_to_handler(state, ioCallInfo)) {
        return ZR_TRUE;
    }

    ZrCore_Exception_Throw(state, state->currentExceptionStatus);
    ZR_ABORT();
}

static ZR_FORCE_INLINE TZrBool execution_is_truthy(SZrState *state, const SZrTypeValue *value) {
    if (state == ZR_NULL || value == ZR_NULL) {
        return ZR_FALSE;
    }

    if (ZR_VALUE_IS_TYPE_BOOL(value->type)) {
        return value->value.nativeObject.nativeBool ? ZR_TRUE : ZR_FALSE;
    }
    if (ZR_VALUE_IS_TYPE_INT(value->type)) {
        return value->value.nativeObject.nativeInt64 != 0;
    }
    if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(value->type)) {
        return value->value.nativeObject.nativeUInt64 != 0;
    }
    if (ZR_VALUE_IS_TYPE_FLOAT(value->type)) {
        return value->value.nativeObject.nativeDouble != 0.0;
    }
    if (ZR_VALUE_IS_TYPE_NULL(value->type)) {
        return ZR_FALSE;
    }
    if (ZR_VALUE_IS_TYPE_STRING(value->type)) {
        SZrString *str = ZR_CAST_STRING(state, value->value.object);
        TZrSize len = (str->shortStringLength < ZR_VM_LONG_STRING_FLAG) ? str->shortStringLength : str->longStringLength;
        return len > 0;
    }

    return ZR_TRUE;
}

static TZrBool execution_try_reuse_preinstalled_top_level_closure(SZrState *state,
                                                                  SZrClosure *ownerClosure,
                                                                  SZrFunction *function,
                                                                  TZrStackValuePointer base,
                                                                  SZrTypeValue *destination) {
    TZrUInt32 index;

    if (state == ZR_NULL || ownerClosure == ZR_NULL || ownerClosure->function == ZR_NULL || function == ZR_NULL ||
        base == ZR_NULL || destination == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; index < ownerClosure->function->exportedVariableLength; ++index) {
        const SZrFunctionExportedVariable *binding = &ownerClosure->function->exportedVariables[index];
        SZrTypeValue *existingValue;
        SZrFunction *existingFunction;

        if (binding->exportKind != ZR_MODULE_EXPORT_KIND_FUNCTION ||
            binding->readiness != ZR_MODULE_EXPORT_READY_DECLARATION ||
            binding->callableChildIndex >= ownerClosure->function->childFunctionLength ||
            &ownerClosure->function->childFunctionList[binding->callableChildIndex] != function ||
            binding->stackSlot >= ownerClosure->function->stackSize) {
            continue;
        }

        existingValue =
                execution_inline_frame_get_value_slot(state, ownerClosure->function, base, binding->stackSlot);
        if (existingValue == ZR_NULL) {
            continue;
        }

        existingFunction = execution_try_resolve_vm_metadata_function_fast(state, existingValue, ZR_NULL);
        if (existingFunction != function) {
            continue;
        }

        ZrCore_Value_Copy(state, destination, existingValue);
        return ZR_TRUE;
    }

    for (index = 0; index < ownerClosure->function->topLevelCallableBindingLength; ++index) {
        const SZrFunctionTopLevelCallableBinding *binding = &ownerClosure->function->topLevelCallableBindings[index];
        SZrTypeValue *existingValue;
        SZrFunction *existingFunction;

        if (binding->callableChildIndex >= ownerClosure->function->childFunctionLength ||
            &ownerClosure->function->childFunctionList[binding->callableChildIndex] != function ||
            binding->stackSlot >= ownerClosure->function->stackSize) {
            continue;
        }

        existingValue =
                execution_inline_frame_get_value_slot(state, ownerClosure->function, base, binding->stackSlot);
        if (existingValue == ZR_NULL) {
            continue;
        }

        existingFunction = execution_try_resolve_vm_metadata_function_fast(state, existingValue, ZR_NULL);
        if (existingFunction != function) {
            continue;
        }

        ZrCore_Value_Copy(state, destination, existingValue);
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static TZrBool execution_profile_signed_arithmetic_reads_slot(const TZrInstruction *instruction, TZrUInt16 slot) {
    EZrInstructionCode opcode;

    if (instruction == ZR_NULL) {
        return ZR_FALSE;
    }

    opcode = (EZrInstructionCode)instruction->instruction.operationCode;
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST_PLAIN_DEST):
            return instruction->instruction.operand.operand1[0] == slot;
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK):
            return ZR_FALSE;
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST):
            return instruction->instruction.operand.operand0[0] == slot ||
                   instruction->instruction.operand.operand0[1] == slot;
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED):
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED):
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED):
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED):
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED):
            return instruction->instruction.operand.operand1[0] == slot ||
                   instruction->instruction.operand.operand1[1] == slot;
        default:
            return ZR_FALSE;
    }
}

static void execution_profile_record_load_typed_arithmetic_probe(
        SZrProfileRuntime *profileRuntime,
        const SZrFunction *frameFunction,
        const SZrFunction *previousFrameFunction,
        const TZrInstruction *programCounter,
        const TZrInstruction *previousProgramCounter,
        const TZrInstruction *instruction,
        const TZrInstruction *previousInstruction) {
    EZrInstructionCode previousOpcode;
    TZrUInt16 loadedSlot;

    if (profileRuntime == ZR_NULL || previousInstruction == ZR_NULL || previousProgramCounter == ZR_NULL ||
        frameFunction == ZR_NULL || previousFrameFunction != frameFunction || previousProgramCounter + 1 != programCounter) {
        return;
    }

    previousOpcode = (EZrInstructionCode)previousInstruction->instruction.operationCode;
    if (previousOpcode != ZR_INSTRUCTION_ENUM(GET_STACK) && previousOpcode != ZR_INSTRUCTION_ENUM(GET_CONSTANT)) {
        return;
    }

    loadedSlot = previousInstruction->instruction.operandExtra;
    if (!execution_profile_signed_arithmetic_reads_slot(instruction, loadedSlot)) {
        return;
    }

    if (previousOpcode == ZR_INSTRUCTION_ENUM(GET_STACK)) {
        profileRuntime->quickeningProbeCounts[ZR_PROFILE_QUICKENING_PROBE_GET_STACK_TYPED_ARITHMETIC]++;
    } else {
        profileRuntime->quickeningProbeCounts[ZR_PROFILE_QUICKENING_PROBE_GET_CONSTANT_TYPED_ARITHMETIC]++;
    }
}

#ifdef ZR_VM_HOST_JIT_DISPATCH
#include "execution_jit.inc"
#endif

void ZrCore_Execute(SZrState *state, SZrCallInfo *callInfo) {
    SZrClosure *closure = ZR_NULL;
    TZrStackValuePointer frameFunctionBase = ZR_NULL;
    SZrRawObject *frameCallableObject = ZR_NULL;
    SZrFunction *frameFunction = ZR_NULL;
#ifdef ZR_VM_HOST_JIT_DISPATCH
    TZrBool enteringMethod = ZR_FALSE;
    SZrJitLoopCounter jitLoops[16] = {0};
    TZrUInt32 jitRegion = 0, jitPc = 0;
    TZrBool jitHasLoops = ZR_FALSE;
    EZrJitEntryKind jitKind = ZR_JIT_METHOD;
#endif
    SZrTypeValue *constants = ZR_NULL;
    TZrStackValuePointer base = ZR_NULL;
    SZrTypeValue ret;
    ZrCore_Value_ResetAsNull(&ret);
    const TZrInstruction *programCounter = ZR_NULL;
    const TZrInstruction *instructionsEnd = ZR_NULL;
    const TZrInstruction *instructionsEndFast1 = ZR_NULL;
    TZrDebugSignal trap;
    SZrProfileRuntime *profileRuntime;
    TZrBool recordInstructions;
    TZrBool recordHelpers;
    TZrBool fastDispatchMode;
    const TZrInstruction *profilePreviousProgramCounter = ZR_NULL;
    TZrInstruction profilePreviousInstruction;
    SZrFunction *profilePreviousFrameFunction = ZR_NULL;
    SZrTypeValue *opA;
    SZrTypeValue *opB;
    TZrBool verifiedFastBody = ZR_FALSE;
    TZrUInt32 untilBoundary = 0u;
    SZrExecutionAdmission admission = {0};
    SZrExecutionContext executionContext;
#ifdef ZR_VM_HOST_JIT_DISPATCH
    EZrExecutionBoundaryStatus executionBoundaryStatus;
#endif
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
    TZrUInt32 slowFetchAdvance = 1u;
#endif
    /*
     * registers macros
     */

    /*
     *
     */
    if (!ZrCore_GcDomain_MutatorEnter(state)) {
        return;
    }
    if (state->sourceTaskPending && state->sourceTaskFrame == callInfo) {
        ZrCore_Value_AssignMaterializedStackValue(state, &ret, &(state->stackBase.valuePointer + 1)->value);
    }
    execution_admission_suspend(state->executionAdmission);
    admission.previous = state->executionAdmission;
    admission.budget = state->executionBudget;
    admission.callInfo = &callInfo;
    admission.programCounter = &programCounter;
    admission.remaining = &untilBoundary;
    /* Preserve the established first safepoint before instruction 256. */
    admission.mutatorRemaining = ZR_EXECUTION_SAFEPOINT_POLL_INSTRUCTION_BUDGET - 1u;
    state->executionAdmission = &admission;
    ZrCore_ExecutionContext_Init(&executionContext);

    ZR_INSTRUCTION_DISPATCH_TABLE
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
    /* This reviewed opcode count makes schema changes require a complete table update. */
    enum { ZR_FAST_DISPATCH_OPCODE_COUNT = 252 };
    _Static_assert(ZR_FAST_DISPATCH_OPCODE_COUNT == ZR_INSTRUCTION_ENUM(ENUM_MAX),
                   "Update every fast-dispatch entry when the opcode schema changes");
    static void *const fastDispatchTable[ZR_INSTRUCTION_ENUM(ENUM_MAX)] = {
            [ZR_INSTRUCTION_ENUM(GET_STACK)] = &&LZrFastInstruction_GET_STACK,
            [ZR_INSTRUCTION_ENUM(SET_STACK)] = &&LZrFastInstruction_SET_STACK,
            [ZR_INSTRUCTION_ENUM(GET_CONSTANT)] = &&LZrFastInstruction_GET_CONSTANT,
            [ZR_INSTRUCTION_ENUM(RESET_STACK_NULL)] = &&LZrFastInstruction_RESET_STACK_NULL,
            [ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2)] = &&LZrFastInstruction_RESET_STACK_NULL2,
            [ZR_INSTRUCTION_ENUM(ADD)] = &&LZrFastInstruction_ADD,
            [ZR_INSTRUCTION_ENUM(ADD_INT)] = &&LZrFastInstruction_ADD_INT,
            [ZR_INSTRUCTION_ENUM(ADD_INT_PLAIN_DEST)] = &&LZrFastInstruction_ADD_INT_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(ADD_INT_CONST)] = &&LZrFastInstruction_ADD_INT_CONST,
            [ZR_INSTRUCTION_ENUM(ADD_INT_CONST_PLAIN_DEST)] = &&LZrFastInstruction_ADD_INT_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(ADD_SIGNED)] = &&LZrFastInstruction_ADD_SIGNED,
            [ZR_INSTRUCTION_ENUM(ADD_SIGNED_PLAIN_DEST)] = &&LZrFastInstruction_ADD_SIGNED_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST)] = &&LZrFastInstruction_ADD_SIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(ADD_SIGNED_CONST_PLAIN_DEST)] = &&LZrFastInstruction_ADD_SIGNED_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST)] = &&LZrFastInstruction_ADD_SIGNED_LOAD_CONST,
            [ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST)] = &&LZrFastInstruction_ADD_SIGNED_LOAD_STACK_CONST,
            [ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK)] = &&LZrFastInstruction_ADD_SIGNED_LOAD_STACK,
            [ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST)] =
                    &&LZrFastInstruction_ADD_SIGNED_LOAD_STACK_LOAD_CONST,
            [ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST)] = &&LZrFastInstruction_ADD_SIGNED_MOD_CONST,
            [ZR_INSTRUCTION_ENUM(ADD_UNSIGNED)] = &&LZrFastInstruction_ADD_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_PLAIN_DEST)] = &&LZrFastInstruction_ADD_UNSIGNED_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_CONST)] = &&LZrFastInstruction_ADD_UNSIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(ADD_UNSIGNED_CONST_PLAIN_DEST)] = &&LZrFastInstruction_ADD_UNSIGNED_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(SUB_INT)] = &&LZrFastInstruction_SUB_INT,
            [ZR_INSTRUCTION_ENUM(SUB_INT_PLAIN_DEST)] = &&LZrFastInstruction_SUB_INT_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(SUB_INT_CONST)] = &&LZrFastInstruction_SUB_INT_CONST,
            [ZR_INSTRUCTION_ENUM(SUB_INT_CONST_PLAIN_DEST)] = &&LZrFastInstruction_SUB_INT_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(SUB_SIGNED)] = &&LZrFastInstruction_SUB_SIGNED,
            [ZR_INSTRUCTION_ENUM(SUB_SIGNED_PLAIN_DEST)] = &&LZrFastInstruction_SUB_SIGNED_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST)] = &&LZrFastInstruction_SUB_SIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(SUB_SIGNED_CONST_PLAIN_DEST)] = &&LZrFastInstruction_SUB_SIGNED_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST)] = &&LZrFastInstruction_SUB_SIGNED_LOAD_CONST,
            [ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST)] = &&LZrFastInstruction_SUB_SIGNED_LOAD_STACK_CONST,
            [ZR_INSTRUCTION_ENUM(SUB_UNSIGNED)] = &&LZrFastInstruction_SUB_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_PLAIN_DEST)] = &&LZrFastInstruction_SUB_UNSIGNED_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_CONST)] = &&LZrFastInstruction_SUB_UNSIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(SUB_UNSIGNED_CONST_PLAIN_DEST)] = &&LZrFastInstruction_SUB_UNSIGNED_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(MUL)] = &&LZrFastInstruction_MUL,
            [ZR_INSTRUCTION_ENUM(MUL_SIGNED)] = &&LZrFastInstruction_MUL_SIGNED,
            [ZR_INSTRUCTION_ENUM(MUL_SIGNED_PLAIN_DEST)] = &&LZrFastInstruction_MUL_SIGNED_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST)] = &&LZrFastInstruction_MUL_SIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(MUL_SIGNED_CONST_PLAIN_DEST)] = &&LZrFastInstruction_MUL_SIGNED_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST)] = &&LZrFastInstruction_MUL_SIGNED_LOAD_CONST,
            [ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST)] = &&LZrFastInstruction_MUL_SIGNED_LOAD_STACK_CONST,
            [ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK)] = &&LZrFastInstruction_MUL_SIGNED_LOAD_STACK,
            [ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_PLAIN_DEST)] = &&LZrFastInstruction_MUL_UNSIGNED_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_CONST)] = &&LZrFastInstruction_MUL_UNSIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(MUL_UNSIGNED_CONST_PLAIN_DEST)] = &&LZrFastInstruction_MUL_UNSIGNED_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(TO_FLOAT_SIGNED)] = &&LZrFastInstruction_TO_FLOAT_SIGNED,
            [ZR_INSTRUCTION_ENUM(TO_FLOAT_UNSIGNED)] = &&LZrFastInstruction_TO_FLOAT_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(TO_INT_FLOAT)] = &&LZrFastInstruction_TO_INT_FLOAT,
            [ZR_INSTRUCTION_ENUM(TO_INT_UNSIGNED)] = &&LZrFastInstruction_TO_INT_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(TO_UINT_FLOAT)] = &&LZrFastInstruction_TO_UINT_FLOAT,
            [ZR_INSTRUCTION_ENUM(TO_UINT_SIGNED)] = &&LZrFastInstruction_TO_UINT_SIGNED,
            [ZR_INSTRUCTION_ENUM(NEG_SIGNED)] = &&LZrFastInstruction_NEG_SIGNED,
            [ZR_INSTRUCTION_ENUM(NEG_FLOAT)] = &&LZrFastInstruction_NEG_FLOAT,
            [ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST)] = &&LZrFastInstruction_DIV_SIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(DIV_SIGNED_CONST_PLAIN_DEST)] = &&LZrFastInstruction_DIV_SIGNED_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST)] = &&LZrFastInstruction_DIV_SIGNED_LOAD_CONST,
            [ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST)] = &&LZrFastInstruction_DIV_SIGNED_LOAD_STACK_CONST,
            [ZR_INSTRUCTION_ENUM(DIV_UNSIGNED_CONST)] = &&LZrFastInstruction_DIV_UNSIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(DIV_UNSIGNED_CONST_PLAIN_DEST)] =
                    &&LZrFastInstruction_DIV_UNSIGNED_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(MOD)] = &&LZrFastInstruction_MOD,
            [ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST)] = &&LZrFastInstruction_MOD_SIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(MOD_SIGNED_CONST_PLAIN_DEST)] = &&LZrFastInstruction_MOD_SIGNED_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST)] = &&LZrFastInstruction_MOD_SIGNED_LOAD_CONST,
            [ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST)] = &&LZrFastInstruction_MOD_SIGNED_LOAD_STACK_CONST,
            [ZR_INSTRUCTION_ENUM(MOD_UNSIGNED_CONST)] = &&LZrFastInstruction_MOD_UNSIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(MOD_UNSIGNED_CONST_PLAIN_DEST)] =
                    &&LZrFastInstruction_MOD_UNSIGNED_CONST_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_SIGNED)] = &&LZrFastInstruction_LOGICAL_LESS_EQUAL_SIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL)] = &&LZrFastInstruction_LOGICAL_EQUAL_BOOL,
            [ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL)] = &&LZrFastInstruction_LOGICAL_NOT_EQUAL_BOOL,
            [ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL)] = &&LZrFastInstruction_LOGICAL_NOT_BOOL,
            [ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_SIGNED)] = &&LZrFastInstruction_LOGICAL_EQUAL_SIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_SIGNED_CONST)] = &&LZrFastInstruction_LOGICAL_EQUAL_SIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_SIGNED)] = &&LZrFastInstruction_LOGICAL_NOT_EQUAL_SIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_UNSIGNED)] = &&LZrFastInstruction_LOGICAL_EQUAL_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_UNSIGNED)] = &&LZrFastInstruction_LOGICAL_NOT_EQUAL_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_FLOAT)] = &&LZrFastInstruction_LOGICAL_EQUAL_FLOAT,
            [ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_FLOAT)] = &&LZrFastInstruction_LOGICAL_NOT_EQUAL_FLOAT,
            [ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_STRING)] = &&LZrFastInstruction_LOGICAL_EQUAL_STRING,
            [ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_STRING)] = &&LZrFastInstruction_LOGICAL_NOT_EQUAL_STRING,
            [ZR_INSTRUCTION_ENUM(BITWISE_XOR)] = &&LZrFastInstruction_BITWISE_XOR,
            [ZR_INSTRUCTION_ENUM(SUPER_ARRAY_BIND_ITEMS)] = &&LZrFastInstruction_SUPER_ARRAY_BIND_ITEMS,
            [ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT)] = &&LZrFastInstruction_SUPER_ARRAY_GET_INT,
            [ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_ITEMS)] = &&LZrFastInstruction_SUPER_ARRAY_GET_INT_ITEMS,
            [ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_PLAIN_DEST)] =
                    &&LZrFastInstruction_SUPER_ARRAY_GET_INT_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST)] =
                    &&LZrFastInstruction_SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST,
            [ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT)] = &&LZrFastInstruction_SUPER_ARRAY_SET_INT,
            [ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT_ITEMS)] = &&LZrFastInstruction_SUPER_ARRAY_SET_INT_ITEMS,
            [ZR_INSTRUCTION_ENUM(SUPER_ARRAY_ADD_INT)] = &&LZrFastInstruction_SUPER_ARRAY_ADD_INT,
            [ZR_INSTRUCTION_ENUM(SUPER_ARRAY_ADD_INT4)] = &&LZrFastInstruction_SUPER_ARRAY_ADD_INT4,
            [ZR_INSTRUCTION_ENUM(SUPER_ARRAY_ADD_INT4_CONST)] = &&LZrFastInstruction_SUPER_ARRAY_ADD_INT4_CONST,
            [ZR_INSTRUCTION_ENUM(SUPER_ARRAY_FILL_INT4_CONST)] = &&LZrFastInstruction_SUPER_ARRAY_FILL_INT4_CONST,
            [ZR_INSTRUCTION_ENUM(ITER_INIT)] = &&LZrFastInstruction_ITER_INIT,
            [ZR_INSTRUCTION_ENUM(ITER_MOVE_NEXT)] = &&LZrFastInstruction_ITER_MOVE_NEXT,
            [ZR_INSTRUCTION_ENUM(DYN_ITER_INIT)] = &&LZrFastInstruction_DYN_ITER_INIT,
            [ZR_INSTRUCTION_ENUM(DYN_ITER_MOVE_NEXT)] = &&LZrFastInstruction_DYN_ITER_MOVE_NEXT,
            [ZR_INSTRUCTION_ENUM(ITER_CURRENT)] = &&LZrFastInstruction_ITER_CURRENT,
            [ZR_INSTRUCTION_ENUM(SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE)] =
                    &&LZrFastInstruction_SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE,
            [ZR_INSTRUCTION_ENUM(SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE)] =
                    &&LZrFastInstruction_SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE,
            [ZR_INSTRUCTION_ENUM(JUMP)] = &&LZrFastInstruction_JUMP,
            [ZR_INSTRUCTION_ENUM(JUMP_IF)] = &&LZrFastInstruction_JUMP_IF,
            [ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE)] = &&LZrFastInstruction_JUMP_IF_BOOL_FALSE,
            [ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED)] = &&LZrFastInstruction_JUMP_IF_GREATER_SIGNED,
            [ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED)] = &&LZrFastInstruction_JUMP_IF_LESS_EQUAL_SIGNED,
            [ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED)] = &&LZrFastInstruction_JUMP_IF_NOT_EQUAL_SIGNED,
            [ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST)] =
                    &&LZrFastInstruction_JUMP_IF_NOT_EQUAL_SIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(JUMP_IF_NULL)] = &&LZrFastInstruction_JUMP_IF_NULL,
            [ZR_INSTRUCTION_ENUM(FUNCTION_CALL)] = &&LZrFastInstruction_FUNCTION_CALL,
            [ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL)] = &&LZrFastInstruction_KNOWN_VM_CALL,
            [ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL)] = &&LZrFastInstruction_KNOWN_VM_MEMBER_CALL,
            [ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8)] =
                    &&LZrFastInstruction_KNOWN_VM_MEMBER_CALL_LOAD1_U8,
            [ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_CALL)] = &&LZrFastInstruction_KNOWN_NATIVE_CALL,
            [ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL)] =
                    &&LZrFastInstruction_KNOWN_NATIVE_MEMBER_CALL,
            [ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL_RECV_U8)] =
                    &&LZrFastInstruction_KNOWN_NATIVE_MEMBER_CALL_RECV_U8,
            [ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_CALL_NO_ARGS)] =
                    &&LZrFastInstruction_SUPER_FUNCTION_CALL_NO_ARGS,
            [ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS)] =
                    &&LZrFastInstruction_SUPER_KNOWN_VM_CALL_NO_ARGS,
            [ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_CALL_NO_ARGS)] =
                    &&LZrFastInstruction_SUPER_KNOWN_NATIVE_CALL_NO_ARGS,
            [ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_NO_ARGS)] =
                    &&LZrFastInstruction_SUPER_DYN_CALL_NO_ARGS,
            [ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_CACHED)] =
                    &&LZrFastInstruction_SUPER_DYN_CALL_CACHED,
            [ZR_INSTRUCTION_ENUM(DYN_CALL)] = &&LZrFastInstruction_DYN_CALL,
            [ZR_INSTRUCTION_ENUM(SUPER_META_CALL_NO_ARGS)] =
                    &&LZrFastInstruction_SUPER_META_CALL_NO_ARGS,
            [ZR_INSTRUCTION_ENUM(SUPER_META_CALL_CACHED)] =
                    &&LZrFastInstruction_SUPER_META_CALL_CACHED,
            [ZR_INSTRUCTION_ENUM(META_CALL)] = &&LZrFastInstruction_META_CALL,
            [ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT)] = &&LZrFastInstruction_GET_MEMBER_SLOT,
            [ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT)] = &&LZrFastInstruction_SET_MEMBER_SLOT,
            [ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT_NULL)] = &&LZrFastInstruction_SET_MEMBER_SLOT_NULL,
            [ZR_INSTRUCTION_ENUM(GET_BY_INDEX)] = &&LZrFastInstruction_GET_BY_INDEX,
            [ZR_INSTRUCTION_ENUM(CREATE_INLINE_ARRAY)] = &&LZrFastInstruction_CREATE_INLINE_ARRAY,
            [ZR_INSTRUCTION_ENUM(BIND_INLINE_ARRAY_ELEMENT_PLACE)] =
                    &&LZrFastInstruction_BIND_INLINE_ARRAY_ELEMENT_PLACE,
            [ZR_INSTRUCTION_ENUM(FUNCTION_TAIL_CALL)] = &&LZrFastInstruction_FUNCTION_TAIL_CALL,
            [ZR_INSTRUCTION_ENUM(KNOWN_VM_TAIL_CALL)] = &&LZrFastInstruction_KNOWN_VM_TAIL_CALL,
            [ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_TAIL_CALL)] = &&LZrFastInstruction_KNOWN_NATIVE_TAIL_CALL,
            [ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_TAIL_CALL_NO_ARGS)] =
                    &&LZrFastInstruction_SUPER_FUNCTION_TAIL_CALL_NO_ARGS,
            [ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS)] =
                    &&LZrFastInstruction_SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS,
            [ZR_INSTRUCTION_ENUM(SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS)] =
                    &&LZrFastInstruction_SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS,
            [ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_NO_ARGS)] =
                    &&LZrFastInstruction_SUPER_DYN_TAIL_CALL_NO_ARGS,
            [ZR_INSTRUCTION_ENUM(SUPER_DYN_TAIL_CALL_CACHED)] =
                    &&LZrFastInstruction_SUPER_DYN_TAIL_CALL_CACHED,
            [ZR_INSTRUCTION_ENUM(DYN_TAIL_CALL)] = &&LZrFastInstruction_DYN_TAIL_CALL,
            [ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_NO_ARGS)] =
                    &&LZrFastInstruction_SUPER_META_TAIL_CALL_NO_ARGS,
            [ZR_INSTRUCTION_ENUM(SUPER_META_TAIL_CALL_CACHED)] =
                    &&LZrFastInstruction_SUPER_META_TAIL_CALL_CACHED,
            [ZR_INSTRUCTION_ENUM(META_TAIL_CALL)] = &&LZrFastInstruction_META_TAIL_CALL,
            [ZR_INSTRUCTION_ENUM(FUNCTION_RETURN)] = &&LZrFastInstruction_FUNCTION_RETURN,
            /* All other current opcodes retain the ordinary dispatch fallback. */
            [ZR_INSTRUCTION_ENUM(SET_CONSTANT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(GET_CLOSURE)] = &&LZrFastInstruction_GET_CLOSURE,
            [ZR_INSTRUCTION_ENUM(SET_CLOSURE)] = &&LZrFastInstruction_SET_CLOSURE,
            [ZR_INSTRUCTION_ENUM(GETUPVAL)] = &&LZrFastInstruction_GETUPVAL,
            [ZR_INSTRUCTION_ENUM(SETUPVAL)] = &&LZrFastInstruction_SETUPVAL,
            [ZR_INSTRUCTION_ENUM(GET_MEMBER)] = &&LZrFastInstruction_GET_MEMBER,
            [ZR_INSTRUCTION_ENUM(SET_MEMBER)] = &&LZrFastInstruction_SET_MEMBER,
            [ZR_INSTRUCTION_ENUM(SET_BY_INDEX)] = &&LZrFastInstruction_SET_BY_INDEX,
            [ZR_INSTRUCTION_ENUM(ASYNC_START)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(AWAIT_TASK)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(TO_BOOL)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(TO_INT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(TO_UINT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(TO_FLOAT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(TO_STRING)] = &&LZrFastInstruction_TO_STRING,
            [ZR_INSTRUCTION_ENUM(TO_STRUCT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(TO_OBJECT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(ADD_FLOAT)] = &&LZrFastInstruction_ADD_FLOAT,
            [ZR_INSTRUCTION_ENUM(ADD_STRING)] = &&LZrFastInstruction_ADD_STRING,
            [ZR_INSTRUCTION_ENUM(SUB)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SUB_FLOAT)] = &&LZrFastInstruction_SUB_FLOAT,
            [ZR_INSTRUCTION_ENUM(MUL_UNSIGNED)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(MUL_FLOAT)] = &&LZrFastInstruction_MUL_FLOAT,
            [ZR_INSTRUCTION_ENUM(NEG)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(DIV)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(DIV_SIGNED)] = &&LZrFastInstruction_DIV_SIGNED,
            [ZR_INSTRUCTION_ENUM(DIV_UNSIGNED)] = &&LZrFastInstruction_DIV_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(DIV_FLOAT)] = &&LZrFastInstruction_DIV_FLOAT,
            [ZR_INSTRUCTION_ENUM(MOD_SIGNED)] = &&LZrFastInstruction_MOD_SIGNED,
            [ZR_INSTRUCTION_ENUM(MOD_UNSIGNED)] = &&LZrFastInstruction_MOD_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(MOD_FLOAT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(POW)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(POW_SIGNED)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(POW_UNSIGNED)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(POW_FLOAT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SHIFT_LEFT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SHIFT_LEFT_INT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SHIFT_RIGHT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SHIFT_RIGHT_INT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(LOGICAL_NOT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(LOGICAL_AND)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(LOGICAL_OR)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_SIGNED)] = &&LZrFastInstruction_LOGICAL_GREATER_SIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_UNSIGNED)] = &&LZrFastInstruction_LOGICAL_GREATER_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_FLOAT)] = &&LZrFastInstruction_LOGICAL_GREATER_FLOAT,
            [ZR_INSTRUCTION_ENUM(LOGICAL_LESS_SIGNED)] = &&LZrFastInstruction_LOGICAL_LESS_SIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_LESS_UNSIGNED)] = &&LZrFastInstruction_LOGICAL_LESS_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_LESS_FLOAT)] = &&LZrFastInstruction_LOGICAL_LESS_FLOAT,
            [ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_SIGNED)] = &&LZrFastInstruction_LOGICAL_GREATER_EQUAL_SIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_UNSIGNED)] = &&LZrFastInstruction_LOGICAL_GREATER_EQUAL_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_GREATER_EQUAL_FLOAT)] = &&LZrFastInstruction_LOGICAL_GREATER_EQUAL_FLOAT,
            [ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_UNSIGNED)] = &&LZrFastInstruction_LOGICAL_LESS_EQUAL_UNSIGNED,
            [ZR_INSTRUCTION_ENUM(LOGICAL_LESS_EQUAL_FLOAT)] = &&LZrFastInstruction_LOGICAL_LESS_EQUAL_FLOAT,
            [ZR_INSTRUCTION_ENUM(BITWISE_NOT)] = &&LZrFastInstruction_BITWISE_NOT,
            [ZR_INSTRUCTION_ENUM(BITWISE_AND)] = &&LZrFastInstruction_BITWISE_AND,
            [ZR_INSTRUCTION_ENUM(BITWISE_OR)] = &&LZrFastInstruction_BITWISE_OR,
            [ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_LEFT)] = &&LZrFastInstruction_BITWISE_SHIFT_LEFT,
            [ZR_INSTRUCTION_ENUM(BITWISE_SHIFT_RIGHT)] = &&LZrFastInstruction_BITWISE_SHIFT_RIGHT,
            [ZR_INSTRUCTION_ENUM(GET_GLOBAL)] = &&LZrFastInstruction_GET_GLOBAL,
            [ZR_INSTRUCTION_ENUM(GET_SUB_FUNCTION)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(CREATE_CLOSURE)] = &&LZrFastInstruction_CREATE_CLOSURE,
            [ZR_INSTRUCTION_ENUM(CREATE_OBJECT)] = &&LZrFastInstruction_CREATE_OBJECT,
            [ZR_INSTRUCTION_ENUM(CREATE_ARRAY)] = &&LZrFastInstruction_CREATE_ARRAY,
            [ZR_INSTRUCTION_ENUM(OWN_UNIQUE)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_BORROW)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_LOAN)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_SHARE)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_DEGRADE)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(MARK_TO_BE_CLOSED)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(CLOSE_SCOPE)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(TRY)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(END_TRY)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(THROW)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(CATCH)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(END_FINALLY)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SET_PENDING_RETURN)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SET_PENDING_BREAK)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SET_PENDING_CONTINUE)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(TYPEOF)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SUPER_META_GET_CACHED)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SUPER_META_SET_CACHED)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_DETACH)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_WAKE)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_DROP)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(META_GET)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(META_SET)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SUPER_META_GET_STATIC_CACHED)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(SUPER_META_SET_STATIC_CACHED)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(NOP)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_RETURN_LOAN)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_VIEW_SHARED)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_VIEW_MUT)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_INTO_GC_BOX)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(OWN_RETURN_TO_GC)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(PROPERTY_REF_LOAD)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(PROPERTY_REF_STORE)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_MEMBER)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_INDEX)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(FUNCTION_CALL_SPREAD)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_LOCAL)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(REQUIRE_NON_NULL)] = &&LZrFastInstruction_FALLBACK,
            [ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST)] = &&LZrFastInstruction_JUMP_IF_GREATER_EQUAL_SIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST)] = &&LZrFastInstruction_JUMP_IF_GREATER_SIGNED_CONST,
            [ZR_INSTRUCTION_ENUM(ADD_FLOAT_CONST)] = &&LZrFastInstruction_ADD_FLOAT_CONST,
            [ZR_INSTRUCTION_ENUM(MUL_FLOAT_CONST)] = &&LZrFastInstruction_MUL_FLOAT_CONST,
            [ZR_INSTRUCTION_ENUM(MARK_CLOSE_PROXY)] = &&LZrFastInstruction_FALLBACK,
    };
#define ZR_FAST_INSTRUCTION_DISPATCH(INSTRUCTION) goto *fastDispatchTable[ZR_INSTRUCTION_OPCODE(INSTRUCTION)];
#endif
#define FETCH_DEBUG_BASE_SYNC()                                                                                         \
    do {                                                                                                               \
        if (ZR_UNLIKELY(base != callInfo->functionBase.valuePointer + 1)) {                                            \
            base = callInfo->functionBase.valuePointer + 1;                                                            \
        }                                                                                                              \
    } while (0)
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
#define UPDATE_FAST_DISPATCH_MODE()                                                                                     \
    do {                                                                                                               \
        fastDispatchMode = (verifiedFastBody && trap == ZR_DEBUG_SIGNAL_NONE && !recordInstructions &&                                    \
                            state->debugTraceObserver == ZR_NULL)                                                     \
                                   ? ZR_TRUE                                                                          \
                                   : ZR_FALSE;                                                                         \
    } while (0)
#else
/*
 * MSVC falls back to the switch-based dispatcher. In that mode we must force
 * the shared fetch path so `destination` is always initialized before any
 * opcode body that reads it.
 */
#define UPDATE_FAST_DISPATCH_MODE()                                                                                     \
    do {                                                                                                               \
        fastDispatchMode = ZR_FALSE;                                                                                   \
    } while (0)
#endif
#define FAST_PREPARE_DESTINATION_FROM_OFFSET(DESTINATION_OFFSET)                                                        \
    do {                                                                                                               \
        TZrUInt16 fastDestinationOffset__ = (DESTINATION_OFFSET);                                                      \
        if (ZR_UNLIKELY(fastDestinationOffset__ == ZR_INSTRUCTION_USE_RET_FLAG)) {                                     \
            destination = &ret;                                                                                         \
        } else {                                                                                                       \
            destination = FRAME_VALUE_SLOT(fastDestinationOffset__);                                                   \
        }                                                                                                              \
    } while (0)
#define FAST_PREPARE_DESTINATION() FAST_PREPARE_DESTINATION_FROM_OFFSET(E(instruction))
/* Shared dispatch also visits control opcodes whose extra field is a count
 * or flag, rather than a destination. Only actual slot operands may use the
 * verified packed addressing path. */
#define PREPARE_SHARED_DESTINATION()                                                                                   \
    do {                                                                                                               \
        TZrUInt16 offset__ = E(instruction);                                                                           \
        destination = offset__ == ZR_INSTRUCTION_USE_RET_FLAG ? &ret                                                  \
                      : offset__ < currentFunction->stackSize ? FRAME_VALUE_SLOT(offset__) : ZR_NULL;              \
    } while (0)
#define FAST_PREPARE_SIGNED_DESTINATION_FROM_OFFSET(DESTINATION_OFFSET)                                                 \
    do {                                                                                                               \
        TZrUInt16 fastDestinationOffset__ = (DESTINATION_OFFSET);                                                      \
        if (ZR_UNLIKELY(fastDestinationOffset__ == ZR_INSTRUCTION_USE_RET_FLAG)) {                                     \
            destination = &ret;                                                                                         \
        } else {                                                                                                       \
            destination = SIGNED_FRAME_VALUE_SLOT(fastDestinationOffset__);                                            \
        }                                                                                                              \
    } while (0)
#define FAST_PREPARE_SIGNED_DESTINATION() FAST_PREPARE_SIGNED_DESTINATION_FROM_OFFSET(E(instruction))
#define FAST_PREPARE_STACK_DESTINATION_FROM_OFFSET(DESTINATION_OFFSET)                                                  \
    do {                                                                                                               \
        TZrUInt16 fastDestinationOffset__ = (DESTINATION_OFFSET);                                                      \
        EXECUTION_REQUIRE_OPERANDS(fastDestinationOffset__ != ZR_INSTRUCTION_USE_RET_FLAG);                           \
        destination = FRAME_VALUE_SLOT(fastDestinationOffset__);                                                       \
    } while (0)
#define FAST_PREPARE_STACK_DESTINATION() FAST_PREPARE_STACK_DESTINATION_FROM_OFFSET(E(instruction))
#define FETCH_PREPARE_FAST_ONLY(N)                                                                                      \
    do {                                                                                                               \
        ZR_ASSERT(verifiedFastBody);                                                                                   \
        ZR_ASSERT((N) == 1 ? programCounter < instructionsEndFast1 : programCounter + (N) < instructionsEnd);          \
        EXECUTION_MUTATOR_POLL_BEFORE_FETCH(N);                                                                        \
        if ((N) == 1) {                                                                                                \
            instruction = *++programCounter;                                                                           \
        } else {                                                                                                       \
            instruction = *(programCounter += (N));                                                                    \
        }                                                                                                              \
        ZR_ASSERT(programCounter < instructionsEnd);                                                                   \
        ZR_ASSERT(base == callInfo->functionBase.valuePointer + 1);                                                    \
        ZR_ASSERT(base <= state->stackTop.valuePointer &&                                                              \
                  state->stackTop.valuePointer <= state->stackTail.valuePointer);                                      \
    } while (0)
#define FETCH_PREPARE_SHARED(N)                                                                                        \
    do {                                                                                                               \
        EXECUTION_MUTATOR_POLL_BEFORE_FETCH(N);                                                                        \
        if (ZR_LIKELY(fastDispatchMode)) {                                                                             \
            instruction = ((N) == 1 ? *++programCounter : *(programCounter += (N)));                                   \
        } else if (ZR_UNLIKELY(state->debugTraceObserver != ZR_NULL)) {                                                \
            /* Per-instruction observers are independent of pending hook traps. */                                     \
            execution_admission_suspend(&admission);                                                                  \
            trap = ZrCore_Debug_TraceExecution(state, programCounter);                                                  \
            UPDATE_STACK(callInfo);                                                                                    \
            instruction = *(programCounter += (N));                                                                    \
        } else {                                                                                                       \
            ZR_INSTRUCTION_FETCH(instruction,                                                                          \
                                 programCounter,                                                                       \
                                 execution_admission_suspend(&admission); trap = ZrCore_Debug_TraceExecution(state, programCounter); UPDATE_STACK(callInfo),    \
                                 N);                                                                                   \
            if (ZR_UNLIKELY(recordInstructions)) {                                                                     \
                profileRuntime->instructionCounts[(EZrInstructionCode)ZR_INSTRUCTION_OPCODE(instruction)]++;          \
                execution_profile_record_load_typed_arithmetic_probe(profileRuntime,                                  \
                                                                     frameFunction,                                    \
                                                                     profilePreviousFrameFunction,                    \
                                                                     programCounter,                                  \
                                                                     profilePreviousProgramCounter,                   \
                                                                     &instruction,                                    \
                                                                     &profilePreviousInstruction);                    \
                profilePreviousProgramCounter = programCounter;                                                        \
                profilePreviousInstruction = instruction;                                                              \
                profilePreviousFrameFunction = frameFunction;                                                          \
            }                                                                                                          \
            FETCH_DEBUG_BASE_SYNC();                                                                                   \
        }                                                                                                              \
        ZR_ASSERT(programCounter < instructionsEnd);                                                                   \
        ZR_ASSERT(base == callInfo->functionBase.valuePointer + 1);                                                    \
        ZR_ASSERT(base <= state->stackTop.valuePointer &&                                                              \
                  state->stackTop.valuePointer <= state->stackTail.valuePointer);                                      \
        if (ZR_UNLIKELY(!fastDispatchMode)) {                                                                          \
            PREPARE_SHARED_DESTINATION();                                                                              \
        }                                                                                                              \
    } while (0)
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
#define FETCH_PREPARE_OR_BREAK(N)                                                                                       \
    if (ZR_UNLIKELY((N) == 1 ? programCounter >= instructionsEndFast1 : programCounter + (N) >= instructionsEnd))      \
        break;                                                                                                          \
    FETCH_PREPARE_SHARED(N)
/* Hooks, tracing and profiling leave fast dispatch. All opcodes then share one fetch
 * sequence, so that only the fast path is replicated. */
#define FETCH_PREPARE_OR_GOTO_DONE(N)                                                                                  \
    do {                                                                                                               \
        if (ZR_UNLIKELY((N) == 1 ? programCounter >= instructionsEndFast1 : programCounter + (N) >= instructionsEnd)) { \
            goto LZrExecutionDone;                                                                                     \
        }                                                                                                              \
        FETCH_PREPARE_SHARED(N);                                                                                       \
    } while (0)
#define DONE_FAST(N)                                                                                                   \
    do {                                                                                                               \
        FETCH_PREPARE_FAST_ONLY(N);                                                                                    \
        ZR_FAST_INSTRUCTION_DISPATCH(instruction)                                                                      \
    } while (0)
#define DONE_AFTER_TRAP_FAST_ONE() DONE(1)
#define DONE(N)                                                                                                        \
    do {                                                                                                               \
        if (ZR_LIKELY(fastDispatchMode)) {                                                                             \
            FETCH_PREPARE_FAST_ONLY(N);                                                                                \
            ZR_FAST_INSTRUCTION_DISPATCH(instruction)                                                                  \
        }                                                                                                              \
        slowFetchAdvance = (N);                                                                                        \
        goto LZrSlowFetch;                                                                                             \
    } while (0)
#else
#define FETCH_PREPARE_OR_BREAK(N)                                                                                       \
    if (ZR_UNLIKELY(programCounter + (N) >= instructionsEnd))                                                           \
        break;                                                                                                          \
    FETCH_PREPARE_SHARED(N)
#define DONE(N) break
#define DONE_FAST(N) DONE(N)
#define DONE_AFTER_TRAP_FAST_ONE() DONE(1)
#endif
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
#define DONE_SKIP(N) DONE(N)
#else
#define DONE_SKIP(N) do { programCounter += ((N) - 1); } while (0); break
#endif
// extra operand
#define E(INSTRUCTION) INSTRUCTION.instruction.operandExtra
// 4 OPERANDS
#define A0(INSTRUCTION) INSTRUCTION.instruction.operand.operand0[0]
#define B0(INSTRUCTION) INSTRUCTION.instruction.operand.operand0[1]
#define C0(INSTRUCTION) INSTRUCTION.instruction.operand.operand0[2]
#define D0(INSTRUCTION) INSTRUCTION.instruction.operand.operand0[3]
// 2 OPERANDS
#define A1(INSTRUCTION) INSTRUCTION.instruction.operand.operand1[0]
#define B1(INSTRUCTION) INSTRUCTION.instruction.operand.operand1[1]
// 1 OPERAND
#define A2(INSTRUCTION) INSTRUCTION.instruction.operand.operand2[0]

#define BASE(OFFSET) (base + (OFFSET))
#define FRAME_VALUE_SLOT(OFFSET)                                                                   \
    execution_frame_value_slot_signed_fast_inline(                                                 \
            state, currentFunction, base, packedDirectValueBase, (TZrUInt32)(OFFSET), profileRuntime, recordHelpers)
#define SIGNED_FRAME_VALUE_SLOT(OFFSET)                                                             \
    execution_frame_value_slot_signed_fast_inline(                                                  \
            state,                                                                                  \
            currentFunction,                                                                        \
            base,                                                                                   \
            packedDirectValueBase,                                                                  \
            (TZrUInt32)(OFFSET),                                                                     \
            profileRuntime,                                                                         \
            recordHelpers)
#define CONST(OFFSET) (constants + (OFFSET))
/* Operand types and plain-slot contracts are bytecode input, even after the
 * structural verifier has checked the instruction's offsets. */
#define EXECUTION_REQUIRE_OPERANDS(CONDITION)                                                                          \
    do {                                                                                                               \
        if (ZR_UNLIKELY(!(CONDITION))) {                                                                               \
            state->stackTop.valuePointer = callInfo->functionTop.valuePointer;                                         \
            ZrCore_Debug_RunError(state, "invalid operand for bytecode instruction %u",                                \
                                  (unsigned)ZR_INSTRUCTION_OPCODE(instruction));                                       \
        }                                                                                                              \
    } while (0)
#define CLOSURE(OFFSET) (closure->closureValuesExtend[OFFSET])
#define ZrCore_Value_Copy(STATE, DESTINATION, SOURCE)                                                                  \
    execution_copy_value_fast((STATE), (DESTINATION), (SOURCE), profileRuntime, recordHelpers)
#define ZrCore_Stack_GetValue(VALUE_ON_STACK) execution_stack_get_value_fast((VALUE_ON_STACK), profileRuntime, recordHelpers)

#define EXECUTION_STORE_PLAIN_REUSE(REGION, DATA, TYPE)                                                                \
    do {                                                                                                               \
        TZrUInt64 rawValue__ = ZR_CAST(TZrUInt64, (DATA));                                                             \
        EZrValueType executionPlainReuseType__ = (TYPE);                                                               \
        ZR_ASSERT(destination != ZR_NULL);                                                                             \
        ZR_ASSERT(state != ZR_NULL);                                                                                   \
        ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, destination);                                       \
        destination->type = executionPlainReuseType__;                                                                 \
        destination->value.nativeObject.nativeUInt64 = rawValue__;                                                     \
        destination->isGarbageCollectable = ZR_FALSE;                                                                  \
        destination->isNative = ZR_TRUE;                                                                               \
    } while (0)
#define EXECUTION_STORE_PLAIN_DIRECT_TO(DESTINATION_VALUE, REGION, DATA, TYPE)                                         \
    do {                                                                                                               \
        SZrTypeValue *executionPlainDestination__ = (DESTINATION_VALUE);                                               \
        ZR_ASSERT(executionPlainDestination__ != ZR_NULL);                                                             \
        TZrNativeObject executionPlainResult__;                                                                        \
        executionPlainResult__.REGION = (DATA);                                                                        \
        EZrValueType executionPlainType__ = (TYPE);                                                                    \
        TZrBool executionPlainDestinationHasDirtyMetadata__ =                                                           \
                (TZrBool)(executionPlainDestination__->ownershipKind != ZR_OWNERSHIP_VALUE_KIND_NONE ||                \
                          executionPlainDestination__->ownershipControl != ZR_NULL ||                                  \
                          executionPlainDestination__->ownershipWeakRef != ZR_NULL ||                                  \
                          executionPlainDestination__->isGarbageCollectable ||                                         \
                          !executionPlainDestination__->isNative);                                                     \
        TZrBool executionPlainDestinationAllowsMetadata__ = ZR_FALSE;                                                   \
        if (executionPlainDestinationHasDirtyMetadata__) {                                                             \
            executionPlainDestinationAllowsMetadata__ =                                                                 \
                    execution_frame_value_slot_allows_plain_metadata_overwrite(                                        \
                            state, currentFunction, base, executionPlainDestination__);                                \
        }                                                                                                              \
        if (executionPlainDestinationAllowsMetadata__) {                                                               \
            execution_prepare_stack_destination_for_overwrite_no_profile(state, executionPlainDestination__);           \
        } else {                                                                                                       \
            EXECUTION_REQUIRE_OPERANDS(!executionPlainDestinationHasDirtyMetadata__);                                 \
        }                                                                                                              \
        executionPlainDestination__->type = executionPlainType__;                                                     \
        executionPlainDestination__->value.nativeObject.REGION = executionPlainResult__.REGION;                                               \
        if (executionPlainDestinationAllowsMetadata__) {                                                               \
            executionPlainDestination__->isGarbageCollectable = ZR_FALSE;                                              \
            executionPlainDestination__->isNative = ZR_TRUE;                                                           \
            executionPlainDestination__->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_NONE;                                 \
            executionPlainDestination__->ownershipControl = ZR_NULL;                                                   \
            executionPlainDestination__->ownershipWeakRef = ZR_NULL;                                                   \
        }                                                                                                              \
    } while (0)
#define EXECUTION_STORE_PLAIN_DIRECT(REGION, DATA, TYPE)                                                               \
    EXECUTION_STORE_PLAIN_DIRECT_TO(destination, REGION, DATA, TYPE)
#define ALGORITHM_1(REGION, OP, TYPE) EXECUTION_STORE_PLAIN_REUSE(REGION, OP(opA->value.nativeObject.REGION), TYPE);
#define ALGORITHM_2(REGION, OP, TYPE)                                                                                  \
    EXECUTION_STORE_PLAIN_REUSE(REGION, (opA->value.nativeObject.REGION) OP(opB->value.nativeObject.REGION), TYPE);
#define ALGORITHM_CVT_2(CVT, REGION, OP, TYPE)                                                                         \
    EXECUTION_STORE_PLAIN_REUSE(CVT, (opA->value.nativeObject.REGION) OP(opB->value.nativeObject.REGION), TYPE);
/* Two floats or two signed integers compare in place. Mixed operands need a conversion, and other values
 * raise, so both go to the shared helper. */
#define EXECUTE_NUMERIC_COMPARE_BODY(OPERATOR, OPERATION, INSTRUCTION_NAME)                                            \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                       \
        if (ZR_VALUE_IS_TYPE_FLOAT(opA->type) && ZR_VALUE_IS_TYPE_FLOAT(opB->type)) {                                  \
            ALGORITHM_CVT_2(nativeBool, nativeDouble, OPERATOR, ZR_VALUE_TYPE_BOOL);                                   \
        } else if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type)) {                 \
            ALGORITHM_CVT_2(nativeBool, nativeInt64, OPERATOR, ZR_VALUE_TYPE_BOOL);                                    \
        } else {                                                                                                       \
            execution_apply_binary_numeric_compare_or_raise(                                                           \
                    state, (OPERATION), destination, opA, opB, (INSTRUCTION_NAME));                                    \
        }                                                                                                              \
    } while (0)
#define ALGORITHM_CONST_2(REGION, OP, TYPE, RIGHT)                                                                     \
    EXECUTION_STORE_PLAIN_REUSE(REGION, (opA->value.nativeObject.REGION) OP(RIGHT), TYPE);
#define ALGORITHM_FUNC_2(REGION, OP_FUNC, TYPE)                                                                        \
    EXECUTION_STORE_PLAIN_REUSE(REGION, OP_FUNC(opA->value.nativeObject.REGION, opB->value.nativeObject.REGION), TYPE);
#define ALGORITHM_1_DIRECT(REGION, OP, TYPE) EXECUTION_STORE_PLAIN_DIRECT(REGION, OP(opA->value.nativeObject.REGION), TYPE);
#define ALGORITHM_2_DIRECT(REGION, OP, TYPE)                                                                           \
    EXECUTION_STORE_PLAIN_DIRECT(REGION, (opA->value.nativeObject.REGION) OP(opB->value.nativeObject.REGION), TYPE);
#define ALGORITHM_CVT_2_DIRECT(CVT, REGION, OP, TYPE)                                                                  \
    EXECUTION_STORE_PLAIN_DIRECT(CVT, (opA->value.nativeObject.REGION) OP(opB->value.nativeObject.REGION), TYPE);
#define ALGORITHM_CONST_2_DIRECT(REGION, OP, TYPE, RIGHT)                                                              \
    EXECUTION_STORE_PLAIN_DIRECT(REGION, (opA->value.nativeObject.REGION) OP(RIGHT), TYPE);
#define ALGORITHM_FUNC_2_DIRECT(REGION, OP_FUNC, TYPE)                                                                 \
    EXECUTION_STORE_PLAIN_DIRECT(REGION, OP_FUNC(opA->value.nativeObject.REGION, opB->value.nativeObject.REGION), TYPE);
#define EXECUTION_INTEGRAL_VALUE_AS_U64(VALUE)                                                                         \
    (ZR_VALUE_IS_TYPE_UNSIGNED_INT((VALUE)->type) ? (VALUE)->value.nativeObject.nativeUInt64                          \
                                                  : (TZrUInt64)(VALUE)->value.nativeObject.nativeInt64)
#define EXECUTE_BITWISE_NOT_BODY()                                                                                     \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(opA->type));                                                  \
        if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type)) {                                                                \
            ALGORITHM_1(nativeUInt64, ~, ZR_VALUE_TYPE_UINT64);                                                        \
        } else {                                                                                                       \
            ALGORITHM_1(nativeInt64, ~, ZR_VALUE_TYPE_INT64);                                                          \
        }                                                                                                              \
    } while (0)
#define EXECUTE_BITWISE_BINARY_BODY(OP)                                                                                \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type));               \
        if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type) || ZR_VALUE_IS_TYPE_UNSIGNED_INT(opB->type)) {                  \
            EXECUTION_STORE_PLAIN_REUSE(                                                                               \
                    nativeUInt64,                                                                                      \
                    EXECUTION_INTEGRAL_VALUE_AS_U64(opA) OP EXECUTION_INTEGRAL_VALUE_AS_U64(opB),                    \
                    ZR_VALUE_TYPE_UINT64);                                                                             \
        } else {                                                                                                       \
            ALGORITHM_2(nativeInt64, OP, ZR_VALUE_TYPE_INT64);                                                         \
        }                                                                                                              \
    } while (0)
#define EXECUTE_GET_STACK_BODY()                                                                                       \
    do {                                                                                                               \
        TZrUInt16 destinationOffset__ = E(instruction);                                                                \
        SZrTypeValue *source = FRAME_VALUE_SLOT(A2(instruction));                                                      \
        if (destinationOffset__ != ZR_INSTRUCTION_USE_RET_FLAG &&                                                      \
            execution_inline_frame_try_copy_stack_slot_dispatch(                                                       \
                    state,                                                                                             \
                    currentFunction,                                                                                   \
                    base,                                                                                              \
                    destinationOffset__,                                                                               \
                    A2(instruction),                                                                                   \
                    execution_inline_frame_try_copy_stack_slot)) {                                                     \
        } else if ((destination) == &ret) {                                                                            \
            *destination = *source;                                                                                    \
        } else {                                                                                                       \
            ZrCore_Value_Copy(state, destination, source);                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SET_STACK_BODY()                                                                                       \
    do {                                                                                                               \
        TZrStackValuePointer destinationBase__ = BASE(E(instruction));                                                 \
        SZrTypeValue *destinationValue__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        SZrTypeValue *srcValue = FRAME_VALUE_SLOT(A2(instruction));                                                    \
        execution_clear_registered_owner_mirror(state, destinationBase__, destinationValue__);                        \
        if (!execution_inline_frame_try_copy_stack_slot_dispatch(                                                      \
                    state,                                                                                             \
                    currentFunction,                                                                                   \
                    base,                                                                                              \
                    E(instruction),                                                                                    \
                    A2(instruction),                                                                                   \
                    execution_inline_frame_try_copy_stack_slot)) {                                                     \
            execution_assign_stack_value_to_stack_fast_no_profile(state, destinationValue__, srcValue);               \
        }                                                                                                              \
        execution_refresh_registered_owner_mirror(state, destinationBase__, destinationValue__);                      \
    } while (0)
#define EXECUTE_GET_CONSTANT_BODY()                                                                                    \
    do {                                                                                                               \
        if ((destination) == &ret) {                                                                                   \
            *destination = *CONST(A2(instruction));                                                                    \
        } else {                                                                                                       \
            ZrCore_Value_Copy(state, destination, CONST(A2(instruction)));                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_RESET_STACK_NULL_BODY()                                                                                \
    do {                                                                                                               \
        if (ZR_LIKELY(packedDirectValueBase != ZR_NULL && !recordHelpers &&                                            \
                      execution_try_reset_packed_value(BASE(E(instruction)),                                           \
                                                       &packedDirectValueBase[E(instruction)].value))) {               \
            break;                                                                                                     \
        }                                                                                                              \
        if (ZR_UNLIKELY(recordHelpers)) {                                                                              \
            profileRuntime->helperCounts[ZR_PROFILE_HELPER_VALUE_RESET_NULL]++;                                        \
        }                                                                                                              \
        TZrStackValuePointer destinationBase__ = BASE(E(instruction));                                                 \
        SZrTypeValue *destinationValue__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        execution_clear_registered_owner_mirror(state, destinationBase__, destinationValue__);                        \
        execution_reset_stack_value_to_null_fast_no_profile(state, destinationValue__);                               \
    } while (0)
#define EXECUTE_RESET_STACK_NULL2_BODY()                                                                               \
    do {                                                                                                               \
        /* When only the first is reset here, the general path resets it again. */                                     \
        if (ZR_LIKELY(packedDirectValueBase != ZR_NULL && !recordHelpers &&                                            \
                      execution_try_reset_packed_value(BASE(E(instruction)),                                           \
                                                       &packedDirectValueBase[E(instruction)].value) &&                \
                      execution_try_reset_packed_value(BASE(A1(instruction)),                                          \
                                                       &packedDirectValueBase[A1(instruction)].value))) {              \
            break;                                                                                                     \
        }                                                                                                              \
        if (ZR_UNLIKELY(recordHelpers)) {                                                                              \
            profileRuntime->helperCounts[ZR_PROFILE_HELPER_VALUE_RESET_NULL] += 2u;                                   \
        }                                                                                                              \
        TZrStackValuePointer firstBase__ = BASE(E(instruction));                                                       \
        TZrStackValuePointer secondBase__ = BASE(A1(instruction));                                                     \
        SZrTypeValue *firstValue__ = FRAME_VALUE_SLOT(E(instruction));                                                 \
        SZrTypeValue *secondValue__ = FRAME_VALUE_SLOT(A1(instruction));                                               \
        execution_clear_registered_owner_mirror(state, firstBase__, firstValue__);                                     \
        execution_clear_registered_owner_mirror(state, secondBase__, secondValue__);                                   \
        execution_reset_stack_value_to_null_fast_no_profile(state, firstValue__);                                      \
        execution_reset_stack_value_to_null_fast_no_profile(state, secondValue__);                                     \
    } while (0)
/* A property accessor runs script code, which can grow and move the value stack. */
#define RELOAD_FRAME_IF_STACK_MOVED()                                                                                  \
    do {                                                                                                               \
        if (ZR_UNLIKELY(callInfo->functionBase.valuePointer + 1 != base)) {                                            \
            RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);                                                   \
        }                                                                                                              \
    } while (0)

/* Making room for a call can move the stack. It updates base, but not the address of the plain values. */
#define RELOAD_FRAME_IF_STACK_MOVED_BY_WINDOW()                                                                        \
    do {                                                                                                               \
        if (ZR_UNLIKELY(callInfo->functionBase.valuePointer != frameFunctionBase)) {                                   \
            packedDirectValueBase = ZR_NULL;                                                                           \
        }                                                                                                              \
    } while (0)

#define EXECUTE_GET_MEMBER_SLOT_BODY()                                                                                 \
    do {                                                                                                               \
        SZrString *memberName__ = ZR_NULL;                                                                             \
        TZrNativeString memberNativeName__;                                                                            \
        SZrFunctionCallSiteCacheEntry *entry__;                                                                        \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        if (opA != destination && execution_inline_frame_try_get_member_to_slot(                                        \
                    state, currentFunction, base, A1(instruction), B1(instruction), E(instruction), destination)) {    \
            break;                                                                                                     \
        }                                                                                                              \
        entry__ = (opA->type == ZR_VALUE_TYPE_OBJECT || opA->type == ZR_VALUE_TYPE_ARRAY)                            \
                          ? execution_member_try_get_single_slot_cache_entry_dispatch_fast(                            \
                                    currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET)     \
                          : ZR_NULL;                                                                                  \
        if (opA->type != ZR_VALUE_TYPE_OBJECT && opA->type != ZR_VALUE_TYPE_ARRAY &&                                  \
            opA->type != ZR_VALUE_TYPE_STRING) {                                                                       \
            ZrCore_Debug_RunError(state, "GET_MEMBER: receiver must be an object, array, or string");                \
        } else if (!(((opA != destination) &&                                                                           \
                      (opA->type == ZR_VALUE_TYPE_OBJECT || opA->type == ZR_VALUE_TYPE_ARRAY) &&                      \
                      execution_member_try_dispatch_exact_receiver_pair_get_hot_fast_checked_object_profiled(          \
                              state,                                                                                  \
                              currentFunction,                                                                        \
                              B1(instruction),                                                                        \
                              opA,                                                                                    \
                              destination,                                                                            \
                              profileRuntime,                                                                         \
                              recordHelpers)) ||                                                                      \
                     ((opA != destination) &&                                                                           \
                      (opA->type == ZR_VALUE_TYPE_OBJECT || opA->type == ZR_VALUE_TYPE_ARRAY) &&                      \
                      execution_member_try_dispatch_same_prototype_hot_field_get_fast_checked_object(                  \
                              state,                                                                                  \
                              currentFunction,                                                                        \
                              B1(instruction),                                                                        \
                              opA,                                                                                    \
                              destination,                                                                            \
                              profileRuntime,                                                                         \
                              recordHelpers)) ||                                                                      \
                     ((opA != destination) && entry__ != ZR_NULL &&                                                    \
                      execution_member_try_dispatch_same_prototype_instance_field_get_from_entry_fast(                 \
                              state, currentFunction, entry__, opA, destination, profileRuntime, recordHelpers)) ||   \
                     execution_member_get_cached_stack_receiver(                                                        \
                             state, programCounter, currentFunction, B1(instruction), opA, destination))) {           \
            memberName__ = execution_resolve_cached_member_symbol(                                                     \
                    currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET);                    \
            if (memberName__ == ZR_NULL) {                                                                             \
                ZrCore_Debug_RunError(state, "GET_MEMBER_SLOT: cached member lookup failed");                        \
            } else {                                                                                                   \
                memberNativeName__ = ZrCore_String_GetNativeString(memberName__);                                      \
                ZrCore_Debug_RunError(state,                                                                           \
                                      "GET_MEMBER: missing member '%s'",                                             \
                                      memberNativeName__ != ZR_NULL ? memberNativeName__ : "<unknown>");             \
            }                                                                                                          \
        }                                                                                                              \
        RELOAD_FRAME_IF_STACK_MOVED();                                                                                 \
        execution_store_member_result_to_inline_struct_destination_if_needed(                                          \
                state, currentFunction, base, E(instruction), destination);                                             \
    } while (0)
#define EXECUTE_GET_MEMBER_SLOT_BODY_FAST()                                                                            \
    do {                                                                                                               \
        SZrFunctionCallSiteCacheEntry *entry__;                                                                        \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        if (opA != destination && execution_inline_frame_try_get_member_to_slot(                                        \
                    state, currentFunction, base, A1(instruction), B1(instruction), E(instruction), destination)) {    \
            break;                                                                                                     \
        }                                                                                                              \
        entry__ = (opA->type == ZR_VALUE_TYPE_OBJECT || opA->type == ZR_VALUE_TYPE_ARRAY)                            \
                          ? execution_member_try_get_single_slot_cache_entry_dispatch_fast(                            \
                                    currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET)     \
                          : ZR_NULL;                                                                                  \
        if (ZR_UNLIKELY(!(opA != destination && entry__ != ZR_NULL &&                                                  \
                           (execution_member_try_dispatch_exact_receiver_pair_get_from_entry_fast(                      \
                                    state, entry__, opA, destination, profileRuntime, recordHelpers) ||                \
                           execution_member_try_dispatch_same_prototype_hot_field_get_from_entry_fast(                 \
                                   state, currentFunction, entry__, opA, destination, profileRuntime, recordHelpers) || \
                           execution_member_try_dispatch_same_prototype_instance_field_get_from_entry_fast(            \
                                   state, currentFunction, entry__, opA, destination, profileRuntime, recordHelpers))))) { \
            EXECUTE_GET_MEMBER_SLOT_BODY();                                                                            \
        } else {                                                                                                       \
            execution_store_member_result_to_inline_struct_destination_if_needed(                                          \
                    state, currentFunction, base, E(instruction), destination);                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SET_MEMBER_SLOT_BODY()                                                                                 \
    do {                                                                                                               \
        SZrFunctionCallSiteCacheEntry *entry__;                                                                        \
        SZrFunctionCallSiteCacheEntry *initializationEntry__;                                                          \
        SZrTypeValue materializedAssignedValue__;                                                                      \
        const SZrTypeValue *effectiveAssignedValue__;                                                                  \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        initializationEntry__ = execution_member_get_cache_entry_dispatch_fast(                                      \
                currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET);                        \
        if (initializationEntry__ != ZR_NULL &&                                                                       \
            execution_function_member_entry_has_flag(                                                                 \
                    currentFunction,                                                                                   \
                    initializationEntry__->memberEntryIndex,                                                           \
                    ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE)) {                                              \
            SZrString *memberName__ = execution_resolve_function_member_symbol(                                        \
                    currentFunction, initializationEntry__->memberEntryIndex);                                         \
            if (memberName__ != ZR_NULL &&                                                                             \
                execution_inline_frame_try_initialize_member_from_slot(                                                \
                        state, currentFunction, base, A1(instruction), B1(instruction),                                \
                        E(instruction), FRAME_VALUE_SLOT(E(instruction)))) {                                            \
                break;                                                                                                 \
            }                                                                                                          \
            effectiveAssignedValue__ = execution_effective_member_store_value(                                         \
                    state, currentFunction, base, E(instruction), destination, &materializedAssignedValue__);          \
            if (memberName__ == ZR_NULL ||                                                                             \
                !ZrCore_Object_InitializeMember(state, opA, memberName__, effectiveAssignedValue__)) {                  \
                ZrCore_Debug_RunError(state, "SET_MEMBER_SLOT: immutable field initialization failed");              \
            }                                                                                                          \
            break;                                                                                                     \
        }                                                                                                              \
        if (execution_inline_frame_try_set_member_from_slot(                                                           \
                    state, currentFunction, base, A1(instruction), B1(instruction), E(instruction),                    \
                    FRAME_VALUE_SLOT(E(instruction)))) {                                                              \
            break;                                                                                                     \
        }                                                                                                              \
        effectiveAssignedValue__ = execution_effective_member_store_value(                                             \
                state, currentFunction, base, E(instruction), destination, &materializedAssignedValue__);              \
        entry__ = (opA->type == ZR_VALUE_TYPE_OBJECT || opA->type == ZR_VALUE_TYPE_ARRAY)                            \
                          ? execution_member_try_get_single_slot_cache_entry_dispatch_fast(                            \
                                    currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET)     \
                          : ZR_NULL;                                                                                  \
        if (opA->type != ZR_VALUE_TYPE_OBJECT && opA->type != ZR_VALUE_TYPE_ARRAY) {                                  \
            ZrCore_Debug_RunError(state, "SET_MEMBER: receiver must be a writable object member");                   \
        } else if (!(execution_member_try_dispatch_exact_receiver_pair_set_hot_fast_checked_object_profiled(          \
                             state,                                                                                   \
                             currentFunction,                                                                         \
                             B1(instruction),                                                                         \
                             opA,                                                                                     \
                             effectiveAssignedValue__,                                                                 \
                             profileRuntime,                                                                          \
                             recordHelpers) ||                                                                        \
                     execution_member_try_dispatch_same_prototype_hot_field_set_fast_checked_object(                  \
                             state,                                                                                   \
                             currentFunction,                                                                         \
                             B1(instruction),                                                                         \
                             opA,                                                                                     \
                             effectiveAssignedValue__,                                                                 \
                             profileRuntime,                                                                          \
                             recordHelpers) ||                                                                        \
                     (entry__ != ZR_NULL &&                                                                            \
                      execution_member_try_dispatch_same_prototype_instance_field_set_from_entry_fast(                 \
                              state, currentFunction, entry__, opA, effectiveAssignedValue__, profileRuntime, recordHelpers)) || \
                     execution_member_set_cached_stack_receiver(                                                       \
                             state, programCounter, currentFunction, B1(instruction), opA, effectiveAssignedValue__))) { \
            if (execution_resolve_cached_member_symbol(                                                                \
                        currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET) == ZR_NULL) {   \
                ZrCore_Debug_RunError(state, "SET_MEMBER_SLOT: cached member store failed");                         \
            } else {                                                                                                   \
                ZrCore_Debug_RunError(state, "SET_MEMBER: receiver must be a writable object member");               \
            }                                                                                                          \
        }                                                                                                              \
        RELOAD_FRAME_IF_STACK_MOVED();                                                                                 \
    } while (0)
#define EXECUTE_SET_MEMBER_SLOT_BODY_FAST()                                                                            \
    do {                                                                                                               \
        SZrFunctionCallSiteCacheEntry *entry__;                                                                        \
        SZrFunctionCallSiteCacheEntry *initializationEntry__;                                                          \
        SZrTypeValue materializedAssignedValue__;                                                                      \
        const SZrTypeValue *effectiveAssignedValue__;                                                                  \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        initializationEntry__ = execution_member_get_cache_entry_dispatch_fast(                                      \
                currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET);                        \
        if (initializationEntry__ != ZR_NULL &&                                                                       \
            execution_function_member_entry_has_flag(                                                                 \
                    currentFunction,                                                                                   \
                    initializationEntry__->memberEntryIndex,                                                           \
                    ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE)) {                                              \
            EXECUTE_SET_MEMBER_SLOT_BODY();                                                                            \
            break;                                                                                                     \
        }                                                                                                              \
        if (execution_inline_frame_try_set_member_from_slot(                                                           \
                    state, currentFunction, base, A1(instruction), B1(instruction), E(instruction), destination)) {    \
            break;                                                                                                     \
        }                                                                                                              \
        effectiveAssignedValue__ = execution_effective_member_store_value(                                             \
                state, currentFunction, base, E(instruction), destination, &materializedAssignedValue__);              \
        entry__ = (opA->type == ZR_VALUE_TYPE_OBJECT || opA->type == ZR_VALUE_TYPE_ARRAY)                            \
                          ? execution_member_try_get_single_slot_cache_entry_dispatch_fast(                            \
                                    currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET)     \
                          : ZR_NULL;                                                                                  \
        if (ZR_UNLIKELY(!(entry__ != ZR_NULL &&                                                                       \
                          (execution_member_try_dispatch_exact_receiver_pair_set_from_entry_fast(                      \
                                   state, entry__, opA, effectiveAssignedValue__, profileRuntime, recordHelpers) ||   \
                           execution_member_try_dispatch_same_prototype_hot_field_set_from_entry_fast(                 \
                                   state, currentFunction, entry__, opA, effectiveAssignedValue__, profileRuntime, recordHelpers) || \
                           execution_member_try_dispatch_same_prototype_instance_field_set_from_entry_fast(            \
                                   state, currentFunction, entry__, opA, effectiveAssignedValue__, profileRuntime, recordHelpers))))) { \
            EXECUTE_SET_MEMBER_SLOT_BODY();                                                                            \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SET_MEMBER_SLOT_NULL_BODY()                                                                            \
    do {                                                                                                               \
        SZrFunctionCallSiteCacheEntry *entry__;                                                                        \
        SZrFunctionCallSiteCacheEntry *initializationEntry__;                                                          \
        SZrTypeValue nullValue__;                                                                                      \
        ZrCore_Value_ResetAsNullNoProfile(&nullValue__);                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        initializationEntry__ = execution_member_get_cache_entry_dispatch_fast(                                      \
                currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET);                        \
        if (initializationEntry__ != ZR_NULL &&                                                                       \
            execution_function_member_entry_has_flag(                                                                 \
                    currentFunction,                                                                                   \
                    initializationEntry__->memberEntryIndex,                                                           \
                    ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE)) {                                              \
            SZrString *memberName__ = execution_resolve_function_member_symbol(                                        \
                    currentFunction, initializationEntry__->memberEntryIndex);                                         \
            if (memberName__ != ZR_NULL &&                                                                             \
                execution_inline_frame_try_initialize_member_from_slot(                                                \
                        state, currentFunction, base, A1(instruction), B1(instruction),                                \
                        UINT32_MAX, &nullValue__)) {                                                                   \
                break;                                                                                                 \
            }                                                                                                          \
            if (memberName__ == ZR_NULL ||                                                                             \
                !ZrCore_Object_InitializeMember(state, opA, memberName__, &nullValue__)) {                              \
                ZrCore_Debug_RunError(state, "SET_MEMBER_SLOT_NULL: immutable field initialization failed");         \
            }                                                                                                          \
            break;                                                                                                     \
        }                                                                                                              \
        if (execution_inline_frame_try_set_member(                                                                     \
                    state, currentFunction, base, A1(instruction), B1(instruction), &nullValue__)) {                   \
            break;                                                                                                     \
        }                                                                                                              \
        entry__ = (opA->type == ZR_VALUE_TYPE_OBJECT || opA->type == ZR_VALUE_TYPE_ARRAY)                            \
                          ? execution_member_try_get_single_slot_cache_entry_dispatch_fast(                            \
                                    currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET)     \
                          : ZR_NULL;                                                                                  \
        if (opA->type != ZR_VALUE_TYPE_OBJECT && opA->type != ZR_VALUE_TYPE_ARRAY) {                                  \
            ZrCore_Debug_RunError(state, "SET_MEMBER_SLOT_NULL_A: receiver must be a writable object member");       \
        } else if (!(execution_member_try_dispatch_exact_receiver_pair_set_hot_fast_checked_object_profiled(          \
                             state,                                                                                   \
                             currentFunction,                                                                         \
                             B1(instruction),                                                                         \
                             opA,                                                                                     \
                             &nullValue__,                                                                            \
                             profileRuntime,                                                                          \
                             recordHelpers) ||                                                                        \
                     execution_member_try_dispatch_same_prototype_hot_field_set_fast_checked_object(                  \
                             state,                                                                                   \
                             currentFunction,                                                                         \
                             B1(instruction),                                                                         \
                             opA,                                                                                     \
                             &nullValue__,                                                                            \
                             profileRuntime,                                                                          \
                             recordHelpers) ||                                                                        \
                     (entry__ != ZR_NULL &&                                                                            \
                      execution_member_try_dispatch_same_prototype_instance_field_set_from_entry_fast(                 \
                              state, currentFunction, entry__, opA, &nullValue__, profileRuntime, recordHelpers)) ||  \
                     execution_member_set_cached_stack_receiver(                                                       \
                             state, programCounter, currentFunction, B1(instruction), opA, &nullValue__))) {          \
            if (execution_resolve_cached_member_symbol(                                                                \
                        currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET) == ZR_NULL) {   \
                ZrCore_Debug_RunError(state, "SET_MEMBER_SLOT_NULL: cached member store failed");                    \
            } else {                                                                                                   \
                ZrCore_Debug_RunError(state, "SET_MEMBER_SLOT_NULL_B: receiver must be a writable object member");   \
            }                                                                                                          \
        }                                                                                                              \
        RELOAD_FRAME_IF_STACK_MOVED();                                                                                 \
    } while (0)
#define EXECUTE_SET_MEMBER_SLOT_NULL_BODY_FAST()                                                                       \
    do {                                                                                                               \
        SZrFunctionCallSiteCacheEntry *entry__;                                                                        \
        SZrFunctionCallSiteCacheEntry *initializationEntry__;                                                          \
        SZrTypeValue nullValue__;                                                                                      \
        ZrCore_Value_ResetAsNullNoProfile(&nullValue__);                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        initializationEntry__ = execution_member_get_cache_entry_dispatch_fast(                                      \
                currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET);                        \
        if (initializationEntry__ != ZR_NULL &&                                                                       \
            execution_function_member_entry_has_flag(                                                                 \
                    currentFunction,                                                                                   \
                    initializationEntry__->memberEntryIndex,                                                           \
                    ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE)) {                                              \
            EXECUTE_SET_MEMBER_SLOT_NULL_BODY();                                                                       \
            break;                                                                                                     \
        }                                                                                                              \
        if (execution_inline_frame_try_set_member(                                                                     \
                    state, currentFunction, base, A1(instruction), B1(instruction), &nullValue__)) {                   \
            break;                                                                                                     \
        }                                                                                                              \
        entry__ = (opA->type == ZR_VALUE_TYPE_OBJECT || opA->type == ZR_VALUE_TYPE_ARRAY)                            \
                          ? execution_member_try_get_single_slot_cache_entry_dispatch_fast(                            \
                                    currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET)     \
                          : ZR_NULL;                                                                                  \
        if (ZR_UNLIKELY(!(entry__ != ZR_NULL &&                                                                       \
                          (execution_member_try_dispatch_exact_receiver_pair_set_from_entry_fast(                      \
                                   state, entry__, opA, &nullValue__, profileRuntime, recordHelpers) ||               \
                           execution_member_try_dispatch_same_prototype_hot_field_set_from_entry_fast(                 \
                                   state, currentFunction, entry__, opA, &nullValue__, profileRuntime, recordHelpers) || \
                           execution_member_try_dispatch_same_prototype_instance_field_set_from_entry_fast(            \
                                   state, currentFunction, entry__, opA, &nullValue__, profileRuntime, recordHelpers))))) { \
            EXECUTE_SET_MEMBER_SLOT_NULL_BODY();                                                                       \
        }                                                                                                              \
    } while (0)
#define EXECUTE_GET_BY_INDEX_BODY()                                                                                    \
    do {                                                                                                               \
        SZrTypeValue stableResult__;                                                                                   \
        TZrBool resolved__ = ZR_FALSE;                                                                                 \
        TZrBool readonlyFastTried__ = ZR_FALSE;                                                                        \
        TZrBool directResultStored__ = ZR_FALSE;                                                                       \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                       \
        if (packedDirectValueBase != ZR_NULL && !recordHelpers &&                                                      \
            object_try_copy_own_entry_by_index(state, opA, opB, destination)) {                                        \
            /* A packed frame has no inline struct slot to store to. */                                                \
        } else if (opA->type != ZR_VALUE_TYPE_OBJECT && opA->type != ZR_VALUE_TYPE_ARRAY) {                            \
            ZrCore_Debug_RunError(state, "GET_BY_INDEX: receiver must be an object or array");                         \
        } else {                                                                                                       \
            TZrBool inlineStructDestination__ =                                                                        \
                    (TZrBool)(E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG &&                                         \
                              execution_frame_slot_is_inline_struct_destination(currentFunction, E(instruction)));     \
            destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));    \
            if (!inlineStructDestination__ && E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG &&                       \
                destination != opA && destination != opB) {                                                           \
                readonlyFastTried__ = ZR_TRUE;                                                                        \
                execution_prepare_destination_for_direct_store_no_profile(state, destination);                         \
                ZrCore_Value_ResetAsNullNoProfile(destination);                                                        \
                resolved__ = ZrCore_Object_TryGetByIndexReadonlyInlineFastStackOperands(                              \
                        state, opA, opB, destination);                                                                \
                if (resolved__) {                                                                                      \
                    if (ZR_UNLIKELY(recordHelpers)) {                                                                  \
                        profileRuntime->helperCounts[ZR_PROFILE_HELPER_GET_BY_INDEX]++;                               \
                    }                                                                                                  \
                    directResultStored__ = ZR_TRUE;                                                                    \
                    UPDATE_BASE(callInfo);                                                                             \
                    destination = FRAME_VALUE_SLOT(E(instruction));                                                    \
                } else if (state->threadStatus != ZR_THREAD_STATUS_FINE) {                                            \
                    SAVE_PC(state, callInfo);                                                                          \
                    goto LZrReturning;                                                                                 \
                }                                                                                                      \
            }                                                                                                          \
            if (!directResultStored__) {                                                                               \
                ZrCore_Value_ResetAsNull(&stableResult__);                                                             \
                if (!readonlyFastTried__) {                                                                            \
                    resolved__ = ZrCore_Object_TryGetByIndexReadonlyInlineFastStackOperands(                          \
                            state, opA, opB, &stableResult__);                                                        \
                }                                                                                                      \
            }                                                                                                          \
            if (!directResultStored__ && resolved__) {                                                                 \
                if (ZR_UNLIKELY(recordHelpers)) {                                                                      \
                    profileRuntime->helperCounts[ZR_PROFILE_HELPER_GET_BY_INDEX]++;                                   \
                }                                                                                                      \
                UPDATE_BASE(callInfo);                                                                                 \
                destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction)); \
            } else if (!directResultStored__ && state->threadStatus != ZR_THREAD_STATUS_FINE) {                       \
                SAVE_PC(state, callInfo);                                                                              \
                goto LZrReturning;                                                                                     \
            } else if (!directResultStored__ && !resolved__) {                                                         \
                PROTECT_E(state, callInfo, {                                                                           \
                    resolved__ = ZrCore_Object_GetByIndexUncheckedStackOperands(                                      \
                            state, opA, opB, &stableResult__);                                                        \
                });                                                                                                    \
                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);                                              \
            }                                                                                                          \
            if (!directResultStored__) {                                                                               \
                if (resolved__) {                                                                                      \
                    if (!execution_store_result_to_inline_struct_destination_if_needed(                                \
                                state, currentFunction, base, E(instruction), &stableResult__)) {                     \
                        execution_copy_value_fast(state, destination, &stableResult__, profileRuntime, recordHelpers); \
                    }                                                                                                  \
                } else {                                                                                               \
                    ZrCore_Debug_RunError(state, "GET_BY_INDEX: receiver must be an object or array");               \
                }                                                                                                      \
            }                                                                                                          \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SET_BY_INDEX_BODY()                                                                                    \
    do {                                                                                                               \
        TZrBool resolved__ = ZR_FALSE;                                                                                 \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                       \
        destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));        \
        if (packedDirectValueBase != ZR_NULL && !recordHelpers) {                                                      \
            /* A packed frame has no inline struct slot to store from. Only a reference needs the barrier, */          \
            /* which can allocate. */                                                                                  \
            if (destination->isGarbageCollectable) {                                                                   \
                SAVE_STATE(state, callInfo);                                                                           \
            }                                                                                                          \
            resolved__ = ZrCore_Object_TryReplaceEntryByIndex(state, opA, opB, destination);                           \
        }                                                                                                              \
        if (resolved__) {                                                                                              \
        } else if (opA->type != ZR_VALUE_TYPE_OBJECT && opA->type != ZR_VALUE_TYPE_ARRAY) {                           \
            ZrCore_Debug_RunError(state, "SET_BY_INDEX: receiver must be an object or array");                       \
        } else if (E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG &&                                                 \
                   execution_frame_slot_is_inline_struct_destination(currentFunction, E(instruction))) {             \
            /* Inline payloads have no ordinary value mirror. Materialize before crossing the index contract. */     \
            PROTECT_E(state, callInfo, {                                                                               \
                SZrTypeValue materializedValue__;                                                                      \
                TZrSize rootDepth__ = state->temporaryRootLength;                                                       \
                if (!execution_inline_frame_try_materialize_stack_slot_value(                                         \
                            state, currentFunction, base, E(instruction), &materializedValue__)) {                    \
                    ZrCore_Debug_RunError(state, "SET_BY_INDEX: failed to materialize inline value");                 \
                } else if (!ZrCore_Gc_TemporaryRootPush(state, materializedValue__.value.object)) {                    \
                    ZrCore_Debug_RunError(state, "SET_BY_INDEX: failed to root inline value");                        \
                } else {                                                                                               \
                    UPDATE_BASE(callInfo);                                                                             \
                    resolved__ = ZrCore_Object_SetByIndexUnchecked(                                                    \
                            state, FRAME_VALUE_SLOT(A1(instruction)), FRAME_VALUE_SLOT(B1(instruction)),             \
                            &materializedValue__);                                                                     \
                    ZrCore_Gc_TemporaryRootsRestore(state, rootDepth__);                                                \
                }                                                                                                      \
            });                                                                                                        \
            RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);                                                  \
            if (!resolved__ && state->threadStatus == ZR_THREAD_STATUS_FINE) {                                        \
                ZrCore_Debug_RunError(state, "SET_BY_INDEX: inline value store failed");                             \
            }                                                                                                          \
        } else {                                                                                                       \
            resolved__ = ZrCore_Object_TrySetByIndexReadonlyInlineFastStackOperands(                                  \
                    state, opA, opB, destination);                                                                     \
            if (resolved__) {                                                                                          \
                if (ZR_UNLIKELY(recordHelpers)) {                                                                      \
                    profileRuntime->helperCounts[ZR_PROFILE_HELPER_SET_BY_INDEX]++;                                   \
                }                                                                                                      \
                UPDATE_BASE(callInfo);                                                                                 \
                destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction)); \
            } else if (state->threadStatus != ZR_THREAD_STATUS_FINE) {                                                \
                SAVE_PC(state, callInfo);                                                                              \
                goto LZrReturning;                                                                                     \
            } else {                                                                                                   \
                PROTECT_E(state, callInfo, {                                                                           \
                    resolved__ = ZrCore_Object_SetByIndexUncheckedStackOperands(state, opA, opB, destination);         \
                });                                                                                                    \
                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);                                              \
            }                                                                                                          \
            if (!resolved__) {                                                                                         \
                ZrCore_Debug_RunError(state, "SET_BY_INDEX: receiver must be an object or array");                   \
            }                                                                                                          \
        }                                                                                                              \
    } while (0)
#define EXECUTE_ITER_INIT_BODY(ERROR_MESSAGE__)                                                                        \
    do {                                                                                                               \
        SZrTypeValue stableReceiver__;                                                                                 \
        SZrTypeValue stableResult__;                                                                                   \
        TZrBool resolved__ = ZR_FALSE;                                                                                 \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        stableReceiver__ = *opA;                                                                                       \
        ZrCore_Value_ResetAsNull(&stableResult__);                                                                     \
        PROTECT_E(state, callInfo, {                                                                                   \
            resolved__ = ZrCore_Object_IterInit(state, &stableReceiver__, &stableResult__);                            \
        });                                                                                                            \
        RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);                                                       \
        if (resolved__) {                                                                                              \
            ZrCore_Value_Copy(state, destination, &stableResult__);                                                    \
        } else {                                                                                                       \
            ZrCore_Debug_RunError(state, ERROR_MESSAGE__);                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_ITER_MOVE_NEXT_BODY(ERROR_MESSAGE__, DONE_ON_FAST__)                                                   \
    do {                                                                                                               \
        SZrTypeValue stableReceiver__;                                                                                 \
        SZrTypeValue stableResult__;                                                                                   \
        TZrBool resolved__ = ZR_FALSE;                                                                                 \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        if (ZrCore_Object_TryIterMoveNextCachedArrayFast(state, opA, destination)) {                                  \
            DONE_ON_FAST__(1);                                                                                         \
        }                                                                                                              \
        stableReceiver__ = *opA;                                                                                       \
        ZrCore_Value_ResetAsNull(&stableResult__);                                                                     \
        PROTECT_E(state, callInfo, {                                                                                   \
            resolved__ = ZrCore_Object_IterMoveNext(state, &stableReceiver__, &stableResult__);                        \
        });                                                                                                            \
        RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);                                                       \
        if (resolved__) {                                                                                              \
            ZrCore_Value_Copy(state, destination, &stableResult__);                                                    \
        } else {                                                                                                       \
            ZrCore_Debug_RunError(state, ERROR_MESSAGE__);                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_ITER_CURRENT_BODY(DONE_ON_FAST__)                                                                      \
    do {                                                                                                               \
        SZrTypeValue stableReceiver__;                                                                                 \
        SZrTypeValue stableResult__;                                                                                   \
        TZrBool resolved__ = ZR_FALSE;                                                                                 \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        if (ZrCore_Object_TryIterCurrentCachedMemberFastStackResult(state, opA, destination)) {                       \
            DONE_ON_FAST__(1);                                                                                         \
        }                                                                                                              \
        stableReceiver__ = *opA;                                                                                       \
        ZrCore_Value_ResetAsNull(&stableResult__);                                                                     \
        PROTECT_E(state, callInfo, {                                                                                   \
            resolved__ = ZrCore_Object_IterCurrent(state, &stableReceiver__, &stableResult__);                         \
        });                                                                                                            \
        RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);                                                       \
        if (resolved__) {                                                                                              \
            ZrCore_Value_Copy(state, destination, &stableResult__);                                                    \
        } else {                                                                                                       \
            ZrCore_Debug_RunError(state, "ITER_CURRENT: receiver does not satisfy iterator contract");                \
        }                                                                                                              \
    } while (0)
#define EXECUTE_KNOWN_VM_MEMBER_CALL_BODY()                                                                            \
    do {                                                                                                               \
        TZrSize resultSlot__ = E(instruction);                                                                         \
        TZrUInt16 cacheIndex__ = (TZrUInt16)A1(instruction);                                                           \
        SZrFunctionCallSiteCacheEntry *cacheEntry__;                                                                   \
        TZrSize parametersCount__ = 0u;                                                                                \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        TZrUInt32 argumentSourceStartSlot__;                                                                           \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        cacheEntry__ = execution_member_get_cache_entry_dispatch_fast(                                                 \
                currentFunction, cacheIndex__, ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET);                           \
        parametersCount__ = cacheEntry__ != ZR_NULL ? cacheEntry__->argumentCount : 0u;                               \
        callWindow__ = execution_prepare_frame_layout_call_window(                                                     \
                state, callInfo, currentFunction, &base, (TZrUInt32)resultSlot__, parametersCount__);                 \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "KNOWN_VM_MEMBER_CALL: failed to prepare call frame");                      \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + parametersCount__ + 1;                                          \
        argumentSourceStartSlot__ = (TZrUInt32)(resultSlot__ + 1u);                                                    \
        nextCallInfo__ = execution_pre_call_known_vm_member_fast(state,                                                \
                                                                 callInfo,                                            \
                                                                 programCounter,                                      \
                                                                 currentFunction,                                     \
                                                                 cacheIndex__,                                        \
                                                                 cacheEntry__,                                        \
                                                                 callWindow__,                                        \
                                                                 expectedReturnCount__,                               \
                                                                 BASE(resultSlot__),                                  \
                                                                 base,                                                \
                                                                 argumentSourceStartSlot__,                           \
                                                                 profileRuntime,                                      \
                                                                 recordHelpers);                                      \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            KNOWN_VM_CALL_FAILED("KNOWN_VM_MEMBER_CALL: invalid cached VM member callable");                         \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_KNOWN_VM_MEMBER_CALL_LOAD1_U8_BODY()                                                                   \
    do {                                                                                                               \
        TZrSize resultSlot__ = E(instruction);                                                                         \
        TZrUInt16 cacheIndex__ = (TZrUInt16)instruction.instruction.operand.operand0[0];                              \
        TZrUInt16 receiverSourceSlot__ = (TZrUInt16)instruction.instruction.operand.operand0[1];                      \
        TZrUInt16 argumentSourceSlot__ = (TZrUInt16)instruction.instruction.operand.operand0[2];                      \
        SZrFunctionCallSiteCacheEntry *cacheEntry__;                                                                   \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        TZrUInt32 argumentSourceStartSlot__;                                                                           \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        execution_copy_stack_value_to_stack_fast_no_profile(                                                           \
                state, FRAME_VALUE_SLOT(resultSlot__ + 1u), FRAME_VALUE_SLOT(receiverSourceSlot__));                  \
        execution_copy_stack_value_to_stack_fast_no_profile(                                                           \
                state, FRAME_VALUE_SLOT(resultSlot__ + 2u), FRAME_VALUE_SLOT(argumentSourceSlot__));                  \
        if (ZR_UNLIKELY(recordHelpers)) {                                                                              \
            profileRuntime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY] += 2u;                                         \
        }                                                                                                              \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        cacheEntry__ = execution_member_get_cache_entry_dispatch_fast(                                                 \
                currentFunction, cacheIndex__, ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET);                           \
        callWindow__ = execution_prepare_frame_layout_call_window(                                                     \
                state, callInfo, currentFunction, &base, (TZrUInt32)resultSlot__, 2u);                                \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "KNOWN_VM_MEMBER_CALL_LOAD1_U8: failed to prepare call frame");             \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + 3u;                                                             \
        argumentSourceStartSlot__ = (TZrUInt32)(resultSlot__ + 1u);                                                    \
        nextCallInfo__ = execution_pre_call_known_vm_member_fast(state,                                                \
                                                                 callInfo,                                            \
                                                                 programCounter,                                      \
                                                                 currentFunction,                                     \
                                                                 cacheIndex__,                                        \
                                                                 cacheEntry__,                                        \
                                                                 callWindow__,                                        \
                                                                 expectedReturnCount__,                               \
                                                                 BASE(resultSlot__),                                  \
                                                                 base,                                                \
                                                                 argumentSourceStartSlot__,                           \
                                                                 profileRuntime,                                      \
                                                                 recordHelpers);                                      \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            KNOWN_VM_CALL_FAILED("KNOWN_VM_MEMBER_CALL_LOAD1_U8: invalid cached VM member callable");                \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_KNOWN_VM_CALL_BODY()                                                                                   \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize parametersCount__ = B1(instruction);                                                                   \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunction *resolvedFunction__;                                                                               \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
                                                                                                                        \
        resolvedFunction__ = execution_try_resolve_stateless_vm_function_value_fast(state, opA);                       \
        if (resolvedFunction__ == ZR_NULL) {                                                                           \
            resolvedFunction__ = execution_try_resolve_vm_metadata_function_fast(state, opA, ZR_NULL);                 \
            if (opA->type == ZR_VALUE_TYPE_FUNCTION &&                                                                 \
                (resolvedFunction__ == ZR_NULL || resolvedFunction__->closureValueLength != 0)) {                     \
                resolvedFunction__ = ZR_NULL;                                                                         \
            }                                                                                                          \
        }                                                                                                              \
        if (resolvedFunction__ == ZR_NULL) {                                                                           \
            ZrCore_Debug_RunError(state, "KNOWN_VM_CALL: invalid known VM callable");                                \
        }                                                                                                              \
        callWindow__ = execution_prepare_frame_layout_call_window(                                                     \
                state, callInfo, currentFunction, &base, (TZrUInt32)functionSlot__, parametersCount__);               \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "KNOWN_VM_CALL: failed to prepare call frame");                             \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + parametersCount__ + 1;                                          \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        nextCallInfo__ = execution_pre_call_prepared_resolved_vm_with_argument_source_fast(                           \
                state,                                                                                                \
                callWindow__,                                                                                         \
                resolvedFunction__,                                                                                   \
                parametersCount__,                                                                                    \
                expectedReturnCount__,                                                                                \
                BASE(E(instruction)),                                                                                 \
                base,                                                                                                 \
                (TZrUInt32)(functionSlot__ + 1u));                                                                    \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            KNOWN_VM_CALL_FAILED("KNOWN_VM_CALL: invalid known VM callable");                                        \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_KNOWN_NATIVE_CALL_BODY()                                                                               \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize parametersCount__ = B1(instruction);                                                                   \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window(                                                     \
                state, callInfo, currentFunction, &base, (TZrUInt32)functionSlot__, parametersCount__);               \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "KNOWN_NATIVE_CALL: failed to prepare call frame");                         \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + parametersCount__ + 1;                                          \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        execution_pre_call_known_native_fast(state,                                                                    \
                                             callWindow__,                                                             \
                                             ZrCore_Stack_GetValueNoProfile(callWindow__),                            \
                                             expectedReturnCount__,                                                    \
                                             callWindow__,                                                             \
                                             profileRuntime,                                                           \
                                             recordHelpers);                                                           \
        RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                     \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        execution_store_or_copy_result_to_frame_slot(state,                                                            \
                                                      currentFunction,                                                  \
                                                      base,                                                             \
                                                      E(instruction),                                                   \
                                                      ZrCore_Stack_GetValueNoProfile(callWindow__),                    \
                                                      profileRuntime,                                                   \
                                                      recordHelpers);                                                   \
    } while (0)
#define EXECUTE_KNOWN_NATIVE_MEMBER_CALL_BODY()                                                                        \
    do {                                                                                                               \
        TZrSize resultSlot__ = E(instruction);                                                                         \
        TZrUInt16 cacheIndex__ = (TZrUInt16)A1(instruction);                                                           \
        SZrTypeValue *callableValue__;                                                                                 \
        SZrTypeValue *receiverValue__;                                                                                 \
        TZrSize parametersCount__ = B1(instruction);                                                                   \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callWindow__ = execution_prepare_frame_layout_call_window(                                                     \
                state, callInfo, currentFunction, &base, (TZrUInt32)resultSlot__, parametersCount__);                 \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "KNOWN_NATIVE_MEMBER_CALL: failed to prepare call frame");                  \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + parametersCount__ + 1;                                          \
        callableValue__ = ZrCore_Stack_GetValueNoProfile(callWindow__);                                               \
        receiverValue__ = ZrCore_Stack_GetValueNoProfile(callWindow__ + 1);                                           \
        if (callableValue__ == ZR_NULL || receiverValue__ == ZR_NULL ||                                               \
            !execution_member_get_cached(                                                                              \
                    state, programCounter, currentFunction, cacheIndex__, receiverValue__, callableValue__)) {        \
            ZrCore_Debug_RunError(state, "KNOWN_NATIVE_MEMBER_CALL: invalid cached native member callable");         \
        }                                                                                                              \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        execution_pre_call_known_native_fast(state,                                                                    \
                                             callWindow__,                                                             \
                                             callableValue__,                                                          \
                                             expectedReturnCount__,                                                    \
                                             callWindow__,                                                             \
                                             profileRuntime,                                                           \
                                             recordHelpers);                                                           \
        RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                     \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        execution_store_or_copy_result_to_frame_slot(state,                                                            \
                                                      currentFunction,                                                  \
                                                      base,                                                             \
                                                      (TZrUInt32)resultSlot__,                                          \
                                                      ZrCore_Stack_GetValueNoProfile(callWindow__),                    \
                                                      profileRuntime,                                                   \
                                                      recordHelpers);                                                   \
    } while (0)
#define EXECUTE_KNOWN_NATIVE_MEMBER_CALL_RECV_U8_BODY()                                                                \
    do {                                                                                                               \
        TZrSize resultSlot__ = E(instruction);                                                                         \
        TZrUInt16 cacheIndex__ = (TZrUInt16)instruction.instruction.operand.operand0[0];                              \
        TZrUInt16 receiverSourceSlot__ = (TZrUInt16)instruction.instruction.operand.operand0[1];                      \
        TZrSize parametersCount__ = (TZrSize)instruction.instruction.operand.operand0[2];                             \
        SZrTypeValue *callableValue__;                                                                                 \
        SZrTypeValue *receiverValue__;                                                                                 \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window(                                                     \
                state, callInfo, currentFunction, &base, (TZrUInt32)resultSlot__, parametersCount__);                 \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "KNOWN_NATIVE_MEMBER_CALL_RECV_U8: failed to prepare call frame");          \
        }                                                                                                              \
        RELOAD_FRAME_IF_STACK_MOVED_BY_WINDOW();                                                                       \
        execution_copy_stack_value_to_stack_fast_no_profile(                                                           \
                state, ZrCore_Stack_GetValueNoProfile(callWindow__ + 1), FRAME_VALUE_SLOT(receiverSourceSlot__));     \
        if (ZR_UNLIKELY(recordHelpers)) {                                                                              \
            profileRuntime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;                                             \
        }                                                                                                              \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        state->stackTop.valuePointer = callWindow__ + parametersCount__ + 1;                                          \
        callableValue__ = ZrCore_Stack_GetValueNoProfile(callWindow__);                                               \
        receiverValue__ = ZrCore_Stack_GetValueNoProfile(callWindow__ + 1);                                           \
        if (callableValue__ == ZR_NULL || receiverValue__ == ZR_NULL ||                                               \
            !execution_member_get_cached(                                                                              \
                    state, programCounter, currentFunction, cacheIndex__, receiverValue__, callableValue__)) {        \
            ZrCore_Debug_RunError(state, "KNOWN_NATIVE_MEMBER_CALL_RECV_U8: invalid cached native member callable"); \
        }                                                                                                              \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        execution_pre_call_known_native_fast(state,                                                                    \
                                             callWindow__,                                                             \
                                             callableValue__,                                                          \
                                             expectedReturnCount__,                                                    \
                                             callWindow__,                                                             \
                                             profileRuntime,                                                           \
                                             recordHelpers);                                                           \
        RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                     \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        execution_store_or_copy_result_to_frame_slot(state,                                                            \
                                                      currentFunction,                                                  \
                                                      base,                                                             \
                                                      (TZrUInt32)resultSlot__,                                          \
                                                      ZrCore_Stack_GetValueNoProfile(callWindow__),                    \
                                                      profileRuntime,                                                   \
                                                      recordHelpers);                                                   \
    } while (0)
#define EXECUTE_SUPER_FUNCTION_CALL_NO_ARGS_BODY()                                                                     \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        SZrCallInfo *nextCallInfo__;                                                                                   \
        TZrStackValuePointer callWindow__;                                                                             \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        nextCallInfo__ = execution_pre_call_frame_layout_single_result(                                                \
                state,                                                                                                 \
                callInfo,                                                                                              \
                currentFunction,                                                                                       \
                opA,                                                                                                   \
                &base,                                                                                                 \
                (TZrUInt32)functionSlot__,                                                                             \
                0u,                                                                                                    \
                E(instruction),                                                                                        \
                &callWindow__,                                                                                         \
                profileRuntime,                                                                                        \
                recordHelpers);                                                                                        \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_FUNCTION_CALL_NO_ARGS: failed to prepare call frame");               \
        }                                                                                                              \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_KNOWN_VM_CALL_NO_ARGS_BODY()                                                                     \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        if (currentFunction != ZR_NULL && currentFunction->frameSlotLayouts != ZR_NULL &&                              \
            currentFunction->frameSlotLayoutLength != 0u) {                                                            \
            callWindow__ = execution_prepare_frame_layout_call_window(                                                 \
                    state, callInfo, currentFunction, &base, (TZrUInt32)functionSlot__, 0u);                           \
            if (callWindow__ == ZR_NULL) {                                                                             \
                ZrCore_Debug_RunError(state, "SUPER_KNOWN_VM_CALL_NO_ARGS: failed to prepare call frame");            \
            }                                                                                                          \
            opA = ZrCore_Stack_GetValueNoProfile(callWindow__);                                                        \
        } else {                                                                                                       \
            opA = FRAME_VALUE_SLOT(functionSlot__);                                                                    \
            execution_stage_frame_layout_call_values(state, currentFunction, base, (TZrUInt32)functionSlot__, 0u);     \
            callWindow__ = BASE(functionSlot__);                                                                       \
        }                                                                                                              \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
                                                                                                                       \
        state->stackTop.valuePointer = callWindow__ + 1;                                                               \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        nextCallInfo__ = execution_pre_call_known_vm_fast(state,                                                       \
                                                          callWindow__,                                                \
                                                          opA,                                                         \
                                                          0,                                                           \
                                                          expectedReturnCount__,                                        \
                                                          BASE(E(instruction)),                                        \
                                                          profileRuntime,                                              \
                                                          recordHelpers);                                              \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            KNOWN_VM_CALL_FAILED("SUPER_KNOWN_VM_CALL_NO_ARGS: invalid known VM callable");                          \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_KNOWN_NATIVE_CALL_NO_ARGS_BODY()                                                                 \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window(                                                     \
                state, callInfo, currentFunction, &base, (TZrUInt32)functionSlot__, 0u);                              \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_KNOWN_NATIVE_CALL_NO_ARGS: failed to prepare call frame");           \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + 1;                                                               \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        execution_pre_call_known_native_fast(state,                                                                    \
                                             callWindow__,                                                             \
                                             ZrCore_Stack_GetValueNoProfile(callWindow__),                            \
                                             expectedReturnCount__,                                                    \
                                             callWindow__,                                                             \
                                             profileRuntime,                                                           \
                                             recordHelpers);                                                           \
        RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                     \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        execution_store_or_copy_result_to_frame_slot(state,                                                            \
                                                      currentFunction,                                                  \
                                                      base,                                                             \
                                                      E(instruction),                                                   \
                                                      ZrCore_Stack_GetValueNoProfile(callWindow__),                    \
                                                      profileRuntime,                                                   \
                                                      recordHelpers);                                                   \
    } while (0)
#define EXECUTE_FUNCTION_CALL_BODY()                                                                                   \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize parametersCount__ = B1(instruction);                                                                   \
        SZrCallInfo *nextCallInfo__;                                                                                   \
        TZrStackValuePointer callWindow__;                                                                             \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        nextCallInfo__ = execution_pre_call_frame_layout_single_result(                                                \
                state,                                                                                                 \
                callInfo,                                                                                              \
                currentFunction,                                                                                       \
                opA,                                                                                                   \
                &base,                                                                                                 \
                (TZrUInt32)functionSlot__,                                                                             \
                parametersCount__,                                                                                     \
                E(instruction),                                                                                        \
                &callWindow__,                                                                                         \
                profileRuntime,                                                                                        \
                recordHelpers);                                                                                        \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "FUNCTION_CALL: failed to prepare call frame");                             \
        }                                                                                                              \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_FUNCTION_CALL_SPREAD_BODY()                                                                            \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize prefixArgumentCount__ = B1(instruction);                                                               \
        SZrCallInfo *nextCallInfo__;                                                                                   \
        TZrStackValuePointer callWindow__;                                                                             \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        nextCallInfo__ = execution_pre_call_frame_layout_spread_single_result(                                         \
                state,                                                                                                 \
                callInfo,                                                                                              \
                currentFunction,                                                                                       \
                &base,                                                                                                 \
                (TZrUInt32)functionSlot__,                                                                             \
                prefixArgumentCount__,                                                                                 \
                E(instruction),                                                                                        \
                &callWindow__,                                                                                         \
                profileRuntime,                                                                                        \
                recordHelpers);                                                                                        \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "FUNCTION_CALL_SPREAD: failed to prepare call frame");                     \
        }                                                                                                              \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_DYN_CALL_NO_ARGS_BODY()                                                                          \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        SZrCallInfo *nextCallInfo__;                                                                                   \
        TZrStackValuePointer callWindow__;                                                                             \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        REQUIRE_DYNAMIC_CALLABLE(opA);                                                                                \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        nextCallInfo__ = execution_pre_call_frame_layout_single_result(                                                \
                state,                                                                                                 \
                callInfo,                                                                                              \
                currentFunction,                                                                                       \
                opA,                                                                                                   \
                &base,                                                                                                 \
                (TZrUInt32)functionSlot__,                                                                             \
                0u,                                                                                                    \
                E(instruction),                                                                                        \
                &callWindow__,                                                                                         \
                profileRuntime,                                                                                        \
                recordHelpers);                                                                                        \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_DYN_CALL_NO_ARGS: failed to prepare call frame");                   \
        }                                                                                                              \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_DYN_CALL_CACHED_BODY()                                                                           \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        const SZrFunctionCallSiteCacheEntry *cacheEntry__ = execution_get_callsite_cache_entry(                       \
                currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_CALL);                          \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrUInt32 argumentSourceStartSlot__;                                                                           \
        SZrTypeValue *callableValue__;                                                                                 \
        TZrBool preparedDynCallTarget__;                                                                               \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        if (cacheEntry__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_DYN_CALL_CACHED: invalid callsite cache");                           \
        }                                                                                                              \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window_with_extra(                                          \
                state,                                                                                                 \
                callInfo,                                                                                              \
                currentFunction,                                                                                       \
                &base,                                                                                                 \
                (TZrUInt32)functionSlot__,                                                                             \
                cacheEntry__->argumentCount,                                                                           \
                1u);                                                                                                   \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_DYN_CALL_CACHED: failed to prepare call frame");                      \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + cacheEntry__->argumentCount + 1;                                \
        functionPointer__ = ZrCore_Function_PrepareOptionalReceiverCall(                                               \
                state, currentFunction, cacheEntry__, callWindow__);                                                  \
        if (functionPointer__ == ZR_NULL) {                                                                           \
            ZrCore_Debug_RunError(state, "dynamic member call: invalid optional receiver metadata");                \
        }                                                                                                            \
        preparedDynCallTarget__ = execution_try_prepare_dyn_call_target_cached(                                        \
                state,                                                                                                \
                currentFunction,                                                                                      \
                B1(instruction),                                                                                      \
                functionPointer__,                                                                                    \
                ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_CALL);                                                            \
        argumentSourceStartSlot__ =                                                                                   \
                (TZrUInt32)(functionSlot__ + (functionPointer__ - callWindow__) +                                      \
                            (preparedDynCallTarget__ ? 0u : 1u));                                                     \
        callableValue__ = ZrCore_Stack_GetValueNoProfile(functionPointer__);                                          \
        REQUIRE_DYNAMIC_CALLABLE(callableValue__);                                                                    \
                                                                                                                        \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        nextCallInfo__ = callableValue__ != ZR_NULL &&                                                                 \
                                  !callableValue__->isNative &&                                                        \
                                  (callableValue__->type == ZR_VALUE_TYPE_FUNCTION ||                                  \
                                   callableValue__->type == ZR_VALUE_TYPE_CLOSURE)                                     \
                                 ? ZrCore_Function_PreCallKnownVmValueWithArgumentSource(                              \
                                           state,                                                                      \
                                           functionPointer__,                                                          \
                                           callableValue__,                                                            \
                                           expectedReturnCount__,                                                      \
                                           BASE(E(instruction)),                                                       \
                                           preparedDynCallTarget__ &&                                                 \
                                                   ZR_FUNCTION_CALLSITE_CACHE_HAS_OPTIONAL_RECEIVER(cacheEntry__->kind) \
                                                   ? ZR_NULL : base,                                                   \
                                           argumentSourceStartSlot__)                                                  \
                                 : ZrCore_Function_PreCall(                                                           \
                                           state, functionPointer__, expectedReturnCount__, BASE(E(instruction)));     \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_DYN_CALL_BODY()                                                                                        \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize parametersCount__ = B1(instruction);                                                                   \
        SZrCallInfo *nextCallInfo__;                                                                                   \
        TZrStackValuePointer callWindow__;                                                                             \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        REQUIRE_DYNAMIC_CALLABLE(opA);                                                                                \
                                                                                                                        \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        nextCallInfo__ = execution_pre_call_frame_layout_single_result(                                                \
                state,                                                                                                 \
                callInfo,                                                                                              \
                currentFunction,                                                                                       \
                opA,                                                                                                   \
                &base,                                                                                                 \
                (TZrUInt32)functionSlot__,                                                                             \
                parametersCount__,                                                                                     \
                E(instruction),                                                                                        \
                &callWindow__,                                                                                         \
                profileRuntime,                                                                                        \
                recordHelpers);                                                                                        \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "DYN_CALL: failed to prepare call frame");                                  \
        }                                                                                                              \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_META_CALL_NO_ARGS_BODY()                                                                         \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window_with_extra(                                          \
                state, callInfo, currentFunction, &base, (TZrUInt32)functionSlot__, 0u, 1u);                          \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_META_CALL_NO_ARGS: failed to prepare call frame");                    \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + 1;                                                              \
        if (!execution_prepare_meta_call_target(state, callWindow__)) {                                                \
            ZrCore_Debug_RunError(state, "SUPER_META_CALL_NO_ARGS: receiver does not define @call");                 \
        }                                                                                                              \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        nextCallInfo__ = ZrCore_Function_PreCall(                                                                      \
                state, callWindow__, expectedReturnCount__, BASE(E(instruction)));                                    \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_META_CALL_CACHED_BODY()                                                                          \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        const SZrFunctionCallSiteCacheEntry *cacheEntry__ = execution_get_callsite_cache_entry(                       \
                currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_META_CALL);                         \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        if (cacheEntry__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_META_CALL_CACHED: invalid callsite cache");                          \
        }                                                                                                              \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window_with_extra(                                          \
                state,                                                                                                 \
                callInfo,                                                                                              \
                currentFunction,                                                                                       \
                &base,                                                                                                 \
                (TZrUInt32)functionSlot__,                                                                             \
                cacheEntry__->argumentCount,                                                                           \
                1u);                                                                                                   \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_META_CALL_CACHED: failed to prepare call frame");                    \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + cacheEntry__->argumentCount + 1;                                \
        if (!execution_prepare_meta_call_target_cached(state,                                                          \
                                                       currentFunction,                                                \
                                                       B1(instruction),                                                \
                                                       callWindow__,                                                   \
                                                       ZR_FUNCTION_CALLSITE_CACHE_KIND_META_CALL)) {                  \
            ZrCore_Debug_RunError(state, "SUPER_META_CALL_CACHED: receiver does not define @call");                  \
        }                                                                                                              \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        nextCallInfo__ = ZrCore_Function_PreCall(                                                                      \
                state, callWindow__, expectedReturnCount__, BASE(E(instruction)));                                    \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_META_CALL_BODY()                                                                                       \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize parametersCount__ = B1(instruction);                                                                   \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window_with_extra(                                          \
                state, callInfo, currentFunction, &base, (TZrUInt32)functionSlot__, parametersCount__, 1u);           \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "META_CALL: failed to prepare call frame");                                 \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + parametersCount__ + 1;                                          \
        if (!execution_prepare_meta_call_target(state, callWindow__)) {                                                \
            ZrCore_Debug_RunError(state, "META_CALL: receiver does not define @call");                               \
        }                                                                                                              \
        parametersCount__++;                                                                                           \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        nextCallInfo__ = ZrCore_Function_PreCall(                                                                      \
                state, callWindow__, expectedReturnCount__, BASE(E(instruction)));                                    \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_FUNCTION_TAIL_CALL_BODY()                                                                              \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize parametersCount__ = B1(instruction);                                                                   \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        if (ZR_UNLIKELY(execution_tail_call_has_inline_argument(                                                       \
                    currentFunction, (TZrUInt32)functionSlot__, parametersCount__))) {                                 \
            EXECUTE_FUNCTION_CALL_BODY();                                                                              \
            break;                                                                                                     \
        }                                                                                                              \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
                                                                                                                       \
        if (packedDirectValueBase != ZR_NULL && opA->isNative && execution_call_window_value_is_callable(opA)) {       \
            /* A native callee never takes over the frame, so stage its arguments once like any call. */               \
            callInfo->context.context.programCounter = programCounter + 1;                                             \
            callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                          \
            nextCallInfo__ = execution_pre_call_frame_layout_generic_single_result(                                    \
                    state, callInfo, currentFunction, &base, (TZrUInt32)functionSlot__, parametersCount__,             \
                    E(instruction), &callWindow__, profileRuntime, recordHelpers);                                     \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                         \
            if (callWindow__ == ZR_NULL) {                                                                             \
                ZrCore_Debug_RunError(state, "FUNCTION_TAIL_CALL: failed to prepare call frame");                      \
            }                                                                                                          \
            if (nextCallInfo__ != ZR_NULL) {                                                                           \
                callInfo = nextCallInfo__;                                                                             \
                goto LZrStart;                                                                                         \
            }                                                                                                          \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
            break;                                                                                                     \
        }                                                                                                              \
        if (!recordHelpers &&                                                                                          \
            execution_try_reuse_packed_tail_frame(                                                                     \
                    state, callInfo, (TZrUInt32)functionSlot__, parametersCount__)) {                                  \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        execution_stage_frame_layout_call_values(                                                                      \
                state, currentFunction, base, (TZrUInt32)functionSlot__, parametersCount__);                          \
        state->stackTop.valuePointer = BASE(functionSlot__) + parametersCount__ + 1;                                  \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        functionPointer__ = BASE(functionSlot__);                                                                      \
        if (execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        callWindow__ = execution_prepare_tail_call_fallback_window(                                                    \
                state, callInfo, &base, functionPointer__);                                                           \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            ZrCore_Debug_RunError(state, "FUNCTION_TAIL_CALL: failed to prepare fallback call frame");               \
        }                                                                                                              \
        functionPointer__ = callWindow__;                                                                              \
        nextCallInfo__ = ZrCore_Function_PreCall(                                                                      \
                state, functionPointer__, expectedReturnCount__, BASE(E(instruction)));                               \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_KNOWN_VM_TAIL_CALL_BODY()                                                                              \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize parametersCount__ = B1(instruction);                                                                   \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        if (ZR_UNLIKELY(execution_tail_call_has_inline_argument(                                                       \
                    currentFunction, (TZrUInt32)functionSlot__, parametersCount__))) {                                 \
            EXECUTE_KNOWN_VM_CALL_BODY();                                                                              \
            break;                                                                                                     \
        }                                                                                                              \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window(                                                     \
                state, callInfo, currentFunction, &base, (TZrUInt32)functionSlot__, parametersCount__);               \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "KNOWN_VM_TAIL_CALL: failed to prepare call frame");                       \
        }                                                                                                              \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList),                                      \
                ZrCore_Stack_GetValueNoProfile(callWindow__));                                                        \
        state->stackTop.valuePointer = callWindow__ + parametersCount__ + 1;                                          \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        functionPointer__ = callWindow__;                                                                              \
        if ((currentFunction == ZR_NULL || currentFunction->frameSlotLayouts == ZR_NULL ||                            \
             currentFunction->frameSlotLayoutLength == 0u) &&                                                          \
            execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        opA = ZrCore_Stack_GetValueNoProfile(functionPointer__);                                                       \
        nextCallInfo__ = execution_pre_call_known_vm_fast(state,                                                       \
                                                          functionPointer__,                                           \
                                                          opA,                                                         \
                                                          parametersCount__,                                           \
                                                          expectedReturnCount__,                                        \
                                                          BASE(E(instruction)),                                        \
                                                          profileRuntime,                                              \
                                                          recordHelpers);                                              \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            KNOWN_VM_CALL_FAILED("KNOWN_VM_TAIL_CALL: invalid known VM callable");                                  \
        } else {                                                                                                       \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_KNOWN_NATIVE_TAIL_CALL_BODY()                                                                          \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize parametersCount__ = B1(instruction);                                                                   \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
                                                                                                                       \
        if (ZR_UNLIKELY(execution_tail_call_has_inline_argument(                                                       \
                    currentFunction, (TZrUInt32)functionSlot__, parametersCount__))) {                                 \
            EXECUTE_KNOWN_NATIVE_CALL_BODY();                                                                          \
            break;                                                                                                     \
        }                                                                                                              \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
                                                                                                                       \
        execution_stage_frame_layout_call_values(                                                                      \
                state, currentFunction, base, (TZrUInt32)functionSlot__, parametersCount__);                          \
        state->stackTop.valuePointer = BASE(functionSlot__) + parametersCount__ + 1;                                  \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        functionPointer__ = BASE(functionSlot__);                                                                      \
        if (execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        callWindow__ = execution_prepare_tail_call_fallback_window(                                                    \
                state, callInfo, &base, functionPointer__);                                                           \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            ZrCore_Debug_RunError(state, "KNOWN_NATIVE_TAIL_CALL: failed to prepare fallback call frame");           \
        }                                                                                                              \
        functionPointer__ = callWindow__;                                                                              \
        opA = ZrCore_Stack_GetValueNoProfile(functionPointer__);                                                       \
        execution_pre_call_known_native_fast(state,                                                                    \
                                             functionPointer__,                                                        \
                                             opA,                                                                      \
                                             expectedReturnCount__,                                                    \
                                             BASE(E(instruction)),                                                     \
                                             profileRuntime,                                                           \
                                             recordHelpers);                                                           \
        callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                            \
        RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                     \
    } while (0)
#define EXECUTE_SUPER_FUNCTION_TAIL_CALL_NO_ARGS_BODY()                                                                \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
                                                                                                                       \
        execution_stage_frame_layout_call_values(state, currentFunction, base, (TZrUInt32)functionSlot__, 0u);         \
        state->stackTop.valuePointer = BASE(functionSlot__) + 1;                                                      \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        functionPointer__ = BASE(functionSlot__);                                                                      \
        if (execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        callWindow__ = execution_prepare_tail_call_fallback_window(state, callInfo, &base, functionPointer__);         \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            ZrCore_Debug_RunError(state, "SUPER_FUNCTION_TAIL_CALL_NO_ARGS: failed to prepare fallback call frame"); \
        }                                                                                                              \
        functionPointer__ = callWindow__;                                                                              \
        nextCallInfo__ = ZrCore_Function_PreCall(                                                                      \
                state, functionPointer__, expectedReturnCount__, BASE(E(instruction)));                               \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS_BODY()                                                                \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
                                                                                                                       \
        execution_stage_frame_layout_call_values(state, currentFunction, base, (TZrUInt32)functionSlot__, 0u);         \
        state->stackTop.valuePointer = BASE(functionSlot__) + 1;                                                      \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        functionPointer__ = BASE(functionSlot__);                                                                      \
        if (execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        callWindow__ = execution_prepare_tail_call_fallback_window(state, callInfo, &base, functionPointer__);         \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            ZrCore_Debug_RunError(state, "SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS: failed to prepare fallback call frame"); \
        }                                                                                                              \
        functionPointer__ = callWindow__;                                                                              \
        opA = ZrCore_Stack_GetValueNoProfile(functionPointer__);                                                       \
        nextCallInfo__ = execution_pre_call_known_vm_fast(state,                                                       \
                                                          functionPointer__,                                           \
                                                          opA,                                                         \
                                                          0,                                                           \
                                                          expectedReturnCount__,                                        \
                                                          BASE(E(instruction)),                                        \
                                                          profileRuntime,                                              \
                                                          recordHelpers);                                              \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            KNOWN_VM_CALL_FAILED("SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS: invalid known VM callable");                     \
        } else {                                                                                                       \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS_BODY()                                                            \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        execution_prepare_known_call(state, currentFunction,                                                         \
                (TZrUInt32)(programCounter - currentFunction->instructionsList), opA);                               \
                                                                                                                       \
        execution_stage_frame_layout_call_values(state, currentFunction, base, (TZrUInt32)functionSlot__, 0u);         \
        state->stackTop.valuePointer = BASE(functionSlot__) + 1;                                                      \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        functionPointer__ = BASE(functionSlot__);                                                                      \
        if (execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        callWindow__ = execution_prepare_tail_call_fallback_window(state, callInfo, &base, functionPointer__);         \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            ZrCore_Debug_RunError(state, "SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS: failed to prepare fallback call frame"); \
        }                                                                                                              \
        functionPointer__ = callWindow__;                                                                              \
        opA = ZrCore_Stack_GetValueNoProfile(functionPointer__);                                                       \
        execution_pre_call_known_native_fast(state,                                                                    \
                                             functionPointer__,                                                        \
                                             opA,                                                                      \
                                             expectedReturnCount__,                                                    \
                                             BASE(E(instruction)),                                                     \
                                             profileRuntime,                                                           \
                                             recordHelpers);                                                           \
        callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                            \
        RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                     \
    } while (0)
#define EXECUTE_SUPER_DYN_TAIL_CALL_NO_ARGS_BODY()                                                                     \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        REQUIRE_DYNAMIC_CALLABLE(opA);                                                                                \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window(                                                     \
                state, callInfo, currentFunction, &base, (TZrUInt32)functionSlot__, 0u);                              \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_DYN_TAIL_CALL_NO_ARGS: failed to prepare call frame");               \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + 1;                                                               \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        functionPointer__ = callWindow__;                                                                              \
        if (execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        nextCallInfo__ = ZrCore_Function_PreCall(                                                                      \
                state, functionPointer__, expectedReturnCount__, BASE(E(instruction)));                               \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_DYN_TAIL_CALL_CACHED_BODY()                                                                      \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        const SZrFunctionCallSiteCacheEntry *cacheEntry__ = execution_get_callsite_cache_entry(                       \
                currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_TAIL_CALL);                     \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        if (cacheEntry__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_DYN_TAIL_CALL_CACHED: invalid callsite cache");                      \
        }                                                                                                              \
                                                                                                                       \
        REQUIRE_DYNAMIC_CALLABLE(FRAME_VALUE_SLOT(functionSlot__));                                                    \
        execution_stage_frame_layout_call_values(                                                                      \
                state, currentFunction, base, (TZrUInt32)functionSlot__, cacheEntry__->argumentCount);                 \
        state->stackTop.valuePointer = BASE(functionSlot__) + cacheEntry__->argumentCount + 1;                        \
        functionPointer__ = ZrCore_Function_PrepareOptionalReceiverCall(                                               \
                state, currentFunction, cacheEntry__, BASE(functionSlot__));                                          \
        if (functionPointer__ == ZR_NULL) {                                                                           \
            ZrCore_Debug_RunError(state, "dynamic member tail call: invalid optional receiver metadata");           \
        }                                                                                                            \
        execution_try_prepare_dyn_call_target_cached(state,                                                            \
                                                     currentFunction,                                                  \
                                                     B1(instruction),                                                  \
                                                     functionPointer__,                                                \
                                                     ZR_FUNCTION_CALLSITE_CACHE_KIND_DYN_TAIL_CALL);                  \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        if (execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        callWindow__ = execution_prepare_tail_call_fallback_window(                                                    \
                state, callInfo, &base, functionPointer__);                                                           \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            ZrCore_Debug_RunError(state, "SUPER_DYN_TAIL_CALL_CACHED: failed to prepare fallback call frame");       \
        }                                                                                                              \
        functionPointer__ = callWindow__;                                                                              \
        nextCallInfo__ = ZrCore_Function_PreCall(                                                                      \
                state, functionPointer__, expectedReturnCount__, BASE(E(instruction)));                               \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_DYN_TAIL_CALL_BODY()                                                                                   \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize parametersCount__ = B1(instruction);                                                                   \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        if (ZR_UNLIKELY(execution_tail_call_has_inline_argument(                                                       \
                    currentFunction, (TZrUInt32)functionSlot__, parametersCount__))) {                                 \
            EXECUTE_DYN_CALL_BODY();                                                                                   \
            break;                                                                                                     \
        }                                                                                                              \
                                                                                                                       \
        opA = FRAME_VALUE_SLOT(functionSlot__);                                                                        \
        EXECUTION_REQUIRE_OPERANDS(!ZR_VALUE_IS_TYPE_NULL(opA->type));                                                \
        REQUIRE_DYNAMIC_CALLABLE(opA);                                                                                \
                                                                                                                       \
        execution_stage_frame_layout_call_values(                                                                      \
                state, currentFunction, base, (TZrUInt32)functionSlot__, parametersCount__);                          \
        state->stackTop.valuePointer = BASE(functionSlot__) + parametersCount__ + 1;                                  \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        functionPointer__ = BASE(functionSlot__);                                                                      \
        if (execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        callWindow__ = execution_prepare_tail_call_fallback_window(                                                    \
                state, callInfo, &base, functionPointer__);                                                           \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            ZrCore_Debug_RunError(state, "DYN_TAIL_CALL: failed to prepare fallback call frame");                    \
        }                                                                                                              \
        functionPointer__ = callWindow__;                                                                              \
        nextCallInfo__ = ZrCore_Function_PreCall(                                                                      \
                state, functionPointer__, expectedReturnCount__, BASE(E(instruction)));                               \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_META_TAIL_CALL_NO_ARGS_BODY()                                                                    \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window_with_extra(                                          \
                state, callInfo, currentFunction, &base, (TZrUInt32)functionSlot__, 0u, 1u);                          \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_META_TAIL_CALL_NO_ARGS: failed to prepare call frame");              \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + 1;                                                              \
        if (!execution_prepare_meta_call_target(state, callWindow__)) {                                                \
            ZrCore_Debug_RunError(state, "SUPER_META_TAIL_CALL_NO_ARGS: receiver does not define @call");            \
        }                                                                                                              \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        functionPointer__ = callWindow__;                                                                              \
        if (execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        nextCallInfo__ = ZrCore_Function_PreCall(                                                                      \
                state, functionPointer__, expectedReturnCount__, BASE(E(instruction)));                               \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_META_TAIL_CALL_CACHED_BODY()                                                                     \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        const SZrFunctionCallSiteCacheEntry *cacheEntry__ = execution_get_callsite_cache_entry(                       \
                currentFunction, B1(instruction), ZR_FUNCTION_CALLSITE_CACHE_KIND_META_TAIL_CALL);                    \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        if (cacheEntry__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_META_TAIL_CALL_CACHED: invalid callsite cache");                     \
        }                                                                                                              \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window_with_extra(                                          \
                state,                                                                                                 \
                callInfo,                                                                                              \
                currentFunction,                                                                                       \
                &base,                                                                                                 \
                (TZrUInt32)functionSlot__,                                                                             \
                cacheEntry__->argumentCount,                                                                           \
                1u);                                                                                                   \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "SUPER_META_TAIL_CALL_CACHED: failed to prepare call frame");               \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + cacheEntry__->argumentCount + 1;                                \
        if (!execution_prepare_meta_call_target_cached(state,                                                          \
                                                       currentFunction,                                                \
                                                       B1(instruction),                                                \
                                                       callWindow__,                                                   \
                                                       ZR_FUNCTION_CALLSITE_CACHE_KIND_META_TAIL_CALL)) {             \
            ZrCore_Debug_RunError(state, "SUPER_META_TAIL_CALL_CACHED: receiver does not define @call");             \
        }                                                                                                              \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        functionPointer__ = callWindow__;                                                                              \
        if (execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        nextCallInfo__ = ZrCore_Function_PreCall(                                                                      \
                state, functionPointer__, expectedReturnCount__, BASE(E(instruction)));                               \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_META_TAIL_CALL_BODY()                                                                                  \
    do {                                                                                                               \
        TZrSize functionSlot__ = A1(instruction);                                                                      \
        TZrSize parametersCount__ = B1(instruction);                                                                   \
        TZrSize expectedReturnCount__ = 1;                                                                             \
        TZrStackValuePointer functionPointer__;                                                                        \
        TZrStackValuePointer callWindow__;                                                                             \
        SZrFunctionStackAnchor callWindowAnchor__;                                                                     \
        SZrCallInfo *nextCallInfo__;                                                                                   \
                                                                                                                       \
        callWindow__ = execution_prepare_frame_layout_call_window_with_extra(                                          \
                state, callInfo, currentFunction, &base, (TZrUInt32)functionSlot__, parametersCount__, 1u);           \
        if (callWindow__ == ZR_NULL) {                                                                                 \
            ZrCore_Debug_RunError(state, "META_TAIL_CALL: failed to prepare call frame");                            \
        }                                                                                                              \
        state->stackTop.valuePointer = callWindow__ + parametersCount__ + 1;                                          \
        if (!execution_prepare_meta_call_target(state, callWindow__)) {                                                \
            ZrCore_Debug_RunError(state, "META_TAIL_CALL: receiver does not define @call");                          \
        }                                                                                                              \
        parametersCount__++;                                                                                           \
                                                                                                                       \
        callInfo->context.context.programCounter = programCounter + 1;                                                 \
        callInfo->callStatus |= ZR_CALL_STATUS_TAIL_CALL;                                                             \
        functionPointer__ = callWindow__;                                                                              \
        if (execution_try_reuse_tail_call_frame(state, callInfo, functionPointer__)) {                                \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
        ZrCore_Function_StackAnchorInit(state, callWindow__, &callWindowAnchor__);                                    \
        nextCallInfo__ = ZrCore_Function_PreCall(                                                                      \
                state, functionPointer__, expectedReturnCount__, BASE(E(instruction)));                               \
        callWindow__ = ZrCore_Function_StackAnchorRestore(state, &callWindowAnchor__);                                \
        if (nextCallInfo__ == ZR_NULL) {                                                                               \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        } else {                                                                                                       \
            callInfo->callStatus &= ~ZR_CALL_STATUS_TAIL_CALL;                                                        \
            callInfo = nextCallInfo__;                                                                                 \
            goto LZrStart;                                                                                             \
        }                                                                                                              \
    } while (0)
#define EXECUTE_FUNCTION_RETURN_BODY()                                                                                 \
    do {                                                                                                               \
        TZrSize returnCount__ = E(instruction);                                                                        \
        TZrSize resultSlot__ = A1(instruction);                                                                        \
        TZrSize variableArguments__ = B1(instruction);                                                                 \
                                                                                                                        \
        const SZrTypeValue *singleReturnValue__ = returnCount__ == 1u ? FRAME_VALUE_SLOT(resultSlot__) : ZR_NULL;     \
        callInfo->context.context.programCounter = programCounter;                                                     \
        if (ZR_LIKELY(returnCount__ == 1u && variableArguments__ == 0u &&                                             \
                      state->exceptionHandlerStackLength == 0u &&                                                      \
                      state->debugHookSignal == 0u && callInfo->expectedReturnCount == 1u &&                          \
                      callInfo->callStatus == ZR_CALL_STATUS_NONE && callInfo->hasReturnDestination &&                \
                      !execution_callinfo_has_pending_close_work(state, callInfo))) {                                  \
            if (currentFunction != ZR_NULL && currentFunction->returnEscapeSlotCount > 0u &&                         \
                ZrCore_Value_IsGarbageCollectable(singleReturnValue__)) {                                              \
                PROTECT_ESH(state, callInfo, ZrCore_Function_ApplyReturnEscape(                                         \
                        state, currentFunction, (TZrUInt32)resultSlot__, singleReturnValue__));                        \
            }                                                                                                          \
            TZrStackValuePointer returnSource__ = BASE(resultSlot__);                                                  \
            const SZrTypeValue *returnSourceValue__ = FRAME_VALUE_SLOT(resultSlot__);                                  \
            SZrCallInfo *previousCallInfo__ = callInfo->previous;                                                     \
            if (state->stackTop.valuePointer < callInfo->functionTop.valuePointer) {                                  \
                state->stackTop.valuePointer = callInfo->functionTop.valuePointer;                                    \
            }                                                                                                          \
            UPDATE_BASE(callInfo);                                                                                     \
            execution_post_call_single_result_resolved_source_fast(                                                   \
                    state, callInfo, returnSource__, returnSourceValue__);                                            \
            trap = callInfo->context.context.trap;                                                                     \
            callInfo = previousCallInfo__;                                                                             \
            goto LZrReturning;                                                                                         \
        }                                                                                                              \
        if (ZR_UNLIKELY(state->exceptionHandlerStackLength > 0u)) {                                                    \
            execution_discard_exception_handlers_for_callinfo_fast(state, callInfo);                                  \
            RESUME_AFTER_NATIVE_CALL(state, callInfo);                                                                 \
        }                                                                                                              \
                                                                                                                       \
        if (state->stackTop.valuePointer < callInfo->functionTop.valuePointer) {                                      \
            state->stackTop.valuePointer = callInfo->functionTop.valuePointer;                                        \
        }                                                                                                              \
        if (currentFunction != ZR_NULL && currentFunction->returnEscapeSlotCount > 0u) {                              \
            for (TZrSize returnIndex__ = 0; returnIndex__ < returnCount__; returnIndex__++) {                         \
                const SZrTypeValue *returnEscapeValue__ =                                                             \
                        FRAME_VALUE_SLOT(resultSlot__ + returnIndex__);                                                \
                if (returnEscapeValue__ != ZR_NULL && ZrCore_Value_IsGarbageCollectable(returnEscapeValue__)) {       \
                    ZrCore_Function_ApplyReturnEscape(state,                                                          \
                                                      currentFunction,                                                 \
                                                      (TZrUInt32)(resultSlot__ + returnIndex__),                      \
                                                      returnEscapeValue__);                                            \
                }                                                                                                      \
            }                                                                                                          \
        }                                                                                                              \
        if (execution_callinfo_has_pending_close_work(state, callInfo)) {                                              \
            ZrCore_Closure_CloseClosure(state,                                                                         \
                                        callInfo->functionBase.valuePointer + 1,                                       \
                                        ZR_THREAD_STATUS_INVALID,                                                      \
                                        ZR_FALSE);                                                                     \
        }                                                                                                              \
        UPDATE_BASE(callInfo);                                                                                         \
                                                                                                                        \
        if (variableArguments__ > 0) {                                                                                 \
            callInfo->functionBase.valuePointer -=                                                                     \
                    callInfo->context.context.variableArgumentCount + variableArguments__;                            \
        }                                                                                                              \
        if (ZR_LIKELY(state->debugHookSignal == 0u &&                                                                  \
                      callInfo->expectedReturnCount == 1u &&                                                           \
                      callInfo->callStatus == ZR_CALL_STATUS_NONE)) {                                                  \
            TZrStackValuePointer returnSource__ = returnCount__ > 0u ? BASE(resultSlot__) : ZR_NULL;                  \
            const SZrTypeValue *returnSourceValue__ = returnCount__ > 0u ? FRAME_VALUE_SLOT(resultSlot__) : ZR_NULL;  \
            execution_post_call_single_result_resolved_source_fast(                                                   \
                    state, callInfo, returnSource__, returnSourceValue__);                                            \
        } else {                                                                                                       \
            state->stackTop.valuePointer = BASE(resultSlot__) + returnCount__;                                        \
            ZrCore_Function_PostCall(state, callInfo, returnCount__);                                                 \
        }                                                                                                              \
        trap = callInfo->context.context.trap;                                                                         \
        goto LZrReturn;                                                                                                \
    } while (0)
#define EXECUTE_GET_STACK_BODY_FAST()                                                                                  \
    do {                                                                                                               \
        if (ZR_LIKELY(packedDirectValueBase != ZR_NULL && !recordHelpers &&                                            \
                      E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG &&                                                 \
                      execution_try_copy_packed_value(&packedDirectValueBase[E(instruction)].value,                    \
                                                      &packedDirectValueBase[(TZrUInt32)A2(instruction)].value))) {    \
            break;                                                                                                     \
        }                                                                                                              \
        TZrUInt16 destinationOffset__ = E(instruction);                                                                \
        const SZrTypeValue *source = FRAME_VALUE_SLOT(A2(instruction));                                                \
        if (ZR_UNLIKELY(recordHelpers)) {                                                                              \
            FAST_PREPARE_DESTINATION_FROM_OFFSET(destinationOffset__);                                                  \
            if (destinationOffset__ != ZR_INSTRUCTION_USE_RET_FLAG &&                                                  \
                execution_inline_frame_try_copy_stack_slot_dispatch(                                                   \
                        state,                                                                                         \
                        currentFunction,                                                                               \
                        base,                                                                                          \
                        destinationOffset__,                                                                           \
                        A2(instruction),                                                                               \
                        execution_inline_frame_try_copy_stack_slot)) {                                                 \
            } else if ((destination) == &ret) {                                                                        \
                *destination = *source;                                                                                \
            } else {                                                                                                   \
                execution_copy_value_fast(state, destination, source, profileRuntime, ZR_TRUE);                        \
            }                                                                                                          \
        } else if (ZR_LIKELY(destinationOffset__ != ZR_INSTRUCTION_USE_RET_FLAG)) {                                   \
            if (!execution_inline_frame_try_copy_stack_slot_dispatch(                                                  \
                        state,                                                                                         \
                        currentFunction,                                                                               \
                        base,                                                                                          \
                        destinationOffset__,                                                                           \
                        A2(instruction),                                                                               \
                        execution_inline_frame_try_copy_stack_slot)) {                                                 \
                execution_copy_stack_value_to_stack_fast_no_profile(                                                   \
                        state, FRAME_VALUE_SLOT(destinationOffset__), source);                                         \
            }                                                                                                          \
        } else {                                                                                                       \
            execution_copy_value_to_ret_fast_no_profile(&ret, source);                                                 \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SET_STACK_BODY_FAST()                                                                                  \
    do {                                                                                                               \
        if (ZR_LIKELY(packedDirectValueBase != ZR_NULL && !recordHelpers &&                                            \
                      execution_try_assign_packed_value(BASE(E(instruction)),                                          \
                                                        &packedDirectValueBase[E(instruction)].value,                  \
                                                        &packedDirectValueBase[(TZrUInt32)A2(instruction)].value))) {  \
            break;                                                                                                     \
        }                                                                                                              \
        TZrStackValuePointer destinationBase__ = BASE(E(instruction));                                                 \
        SZrTypeValue *srcValue = FRAME_VALUE_SLOT(A2(instruction));                                                    \
        SZrTypeValue *stackDestination = FRAME_VALUE_SLOT(E(instruction));                                             \
        execution_clear_registered_owner_mirror(state, destinationBase__, stackDestination);                          \
        if (ZR_UNLIKELY(recordHelpers)) {                                                                              \
            profileRuntime->helperCounts[ZR_PROFILE_HELPER_VALUE_COPY]++;                                              \
        }                                                                                                              \
        if (!execution_inline_frame_try_copy_stack_slot_dispatch(                                                      \
                    state,                                                                                             \
                    currentFunction,                                                                                   \
                    base,                                                                                              \
                    E(instruction),                                                                                    \
                    A2(instruction),                                                                                   \
                    execution_inline_frame_try_copy_stack_slot)) {                                                     \
            execution_assign_stack_value_to_stack_fast_no_profile(state, stackDestination, srcValue);                 \
        }                                                                                                              \
        execution_refresh_registered_owner_mirror(state, destinationBase__, stackDestination);                        \
    } while (0)
#define EXECUTE_GET_CONSTANT_BODY_FAST()                                                                               \
    do {                                                                                                               \
        if (ZR_LIKELY(packedDirectValueBase != ZR_NULL && !recordHelpers &&                                            \
                      E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG &&                                                 \
                      execution_try_copy_packed_value(&packedDirectValueBase[E(instruction)].value,                    \
                                                      CONST(A2(instruction))))) {                                      \
            break;                                                                                                     \
        }                                                                                                              \
        TZrUInt16 destinationOffset__ = E(instruction);                                                                \
        const SZrTypeValue *source = CONST(A2(instruction));                                                           \
        if (ZR_UNLIKELY(recordHelpers)) {                                                                              \
            FAST_PREPARE_DESTINATION_FROM_OFFSET(destinationOffset__);                                                  \
            if ((destination) == &ret) {                                                                               \
                *destination = *source;                                                                                \
            } else {                                                                                                   \
                execution_copy_value_fast(state, destination, source, profileRuntime, ZR_TRUE);                        \
            }                                                                                                          \
        } else if (ZR_LIKELY(destinationOffset__ != ZR_INSTRUCTION_USE_RET_FLAG)) {                                   \
            execution_copy_stack_value_to_stack_fast_no_profile(                                                       \
                    state, FRAME_VALUE_SLOT(destinationOffset__), source);                                             \
        } else {                                                                                                       \
            execution_copy_value_to_ret_fast_no_profile(&ret, source);                                                 \
        }                                                                                                              \
    } while (0)
#define EXECUTE_MATERIALIZE_CONSTANT_SLOT(CONSTANT_INDEX, MATERIALIZED_SLOT)                                           \
    do {                                                                                                               \
        const SZrTypeValue *materializedSource__ = CONST(CONSTANT_INDEX);                                               \
        SZrTypeValue *materializedDestination__ = FRAME_VALUE_SLOT(MATERIALIZED_SLOT);                                  \
        if (ZR_UNLIKELY(recordHelpers)) {                                                                              \
            execution_copy_value_fast(state,                                                                            \
                                      materializedDestination__,                                                        \
                                      materializedSource__,                                                             \
                                      profileRuntime,                                                                   \
                                      ZR_TRUE);                                                                         \
        } else {                                                                                                       \
            execution_copy_stack_value_to_stack_fast_no_profile(state,                                                  \
                                                                materializedDestination__,                             \
                                                                materializedSource__);                                  \
        }                                                                                                              \
    } while (0)
#define EXECUTE_MATERIALIZE_STACK_SLOT(SOURCE_SLOT, MATERIALIZED_SLOT)                                                 \
    do {                                                                                                               \
        const SZrTypeValue *materializedSource__ = FRAME_VALUE_SLOT(SOURCE_SLOT);                                       \
        SZrTypeValue *materializedDestination__ = FRAME_VALUE_SLOT(MATERIALIZED_SLOT);                                  \
        if (ZR_UNLIKELY(recordHelpers)) {                                                                              \
            execution_copy_value_fast(state,                                                                            \
                                      materializedDestination__,                                                        \
                                      materializedSource__,                                                             \
                                      profileRuntime,                                                                   \
                                      ZR_TRUE);                                                                         \
        } else {                                                                                                       \
            execution_copy_stack_value_to_stack_fast_no_profile(state,                                                  \
                                                                materializedDestination__,                             \
                                                                materializedSource__);                                  \
        }                                                                                                              \
    } while (0)
/* Run the check at the instruction boundary, before overwriting an aliased destination. */
#define CHECK_ADD(L, R, OUT) do { if (ZR_UNLIKELY(!ZrCore_Integer_TryAdd((L), (R), (OUT)))) { \
    SAVE_STATE(state, callInfo); ZrCore_Debug_RunError(state, "signed integer addition overflow"); } } while (0)
#define CHECK_SUB(L, R, OUT) do { if (ZR_UNLIKELY(!ZrCore_Integer_TrySubtract((L), (R), (OUT)))) { \
    SAVE_STATE(state, callInfo); ZrCore_Debug_RunError(state, "signed integer subtraction overflow"); } } while (0)
#define EXECUTE_ADD_INT_BODY()                                                                                         \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                       \
        if (ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type)) {                                     \
            if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type)) {                                                              \
                TZrInt64 checkedResult__; \
                CHECK_ADD(opA->value.nativeObject.nativeInt64, opB->value.nativeObject.nativeInt64, &checkedResult__); \
                EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);                                                                \
            } else {                                                                                                   \
                ALGORITHM_2(nativeUInt64, +, opA->type);                                                               \
            }                                                                                                          \
        } else {                                                                                                       \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state, ZR_EXEC_NUMERIC_FALLBACK_ADD, destination, opA, opB, "ADD_INT");                           \
        }                                                                                                              \
    } while (0)
#define EXECUTE_ADD_INT_BODY_PLAIN_DEST()                                                                              \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        const SZrTypeValue *leftValue__ = FRAME_VALUE_SLOT(A1(instruction));                                           \
        const SZrTypeValue *rightValue__ = FRAME_VALUE_SLOT(B1(instruction));                                          \
        if (ZR_VALUE_IS_TYPE_INT(leftValue__->type) && ZR_VALUE_IS_TYPE_INT(rightValue__->type)) {                    \
            if (ZR_VALUE_IS_TYPE_SIGNED_INT(leftValue__->type)) {                                                      \
                TZrInt64 checkedResult__; \
                CHECK_ADD(leftValue__->value.nativeObject.nativeInt64, rightValue__->value.nativeObject.nativeInt64, &checkedResult__); \
                EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                    \
                                                nativeInt64,                                                           \
                                                checkedResult__,                 \
                                                leftValue__->type);                                                   \
            } else {                                                                                                   \
                EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                    \
                                                nativeUInt64,                                                          \
                                                leftValue__->value.nativeObject.nativeUInt64 +                        \
                                                        rightValue__->value.nativeObject.nativeUInt64,                \
                                                leftValue__->type);                                                   \
            }                                                                                                          \
        } else {                                                                                                       \
            destination = plainDestination__;                                                                          \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state, ZR_EXEC_NUMERIC_FALLBACK_ADD, destination, leftValue__, rightValue__, "ADD_INT");          \
        }                                                                                                              \
    } while (0)
#define EXECUTE_ADD_INT_CONST_BODY()                                                                                   \
    do {                                                                                                               \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(constOpB->type));                                             \
        if (ZR_VALUE_IS_TYPE_INT(opA->type)) {                                                                         \
            if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type)) {                                                              \
                TZrInt64 checkedResult__; \
                CHECK_ADD(opA->value.nativeObject.nativeInt64, constOpB->value.nativeObject.nativeInt64, &checkedResult__); \
                EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);               \
            } else {                                                                                                   \
                ALGORITHM_CONST_2(nativeUInt64, +, opA->type, constOpB->value.nativeObject.nativeUInt64);             \
            }                                                                                                          \
        } else {                                                                                                       \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state, ZR_EXEC_NUMERIC_FALLBACK_ADD, destination, opA, constOpB, "ADD_INT_CONST");               \
        }                                                                                                              \
    } while (0)
#define EXECUTE_ADD_INT_CONST_BODY_PLAIN_DEST()                                                                        \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        const SZrTypeValue *leftValue__ = FRAME_VALUE_SLOT(A1(instruction));                                           \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(constOpB->type));                                             \
        if (ZR_VALUE_IS_TYPE_INT(leftValue__->type)) {                                                                 \
            if (ZR_VALUE_IS_TYPE_SIGNED_INT(leftValue__->type)) {                                                      \
                TZrInt64 checkedResult__; \
                CHECK_ADD(leftValue__->value.nativeObject.nativeInt64, constOpB->value.nativeObject.nativeInt64, &checkedResult__); \
                EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                    \
                                                nativeInt64,                                                           \
                                                checkedResult__,                     \
                                                leftValue__->type);                                                   \
            } else {                                                                                                   \
                EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                    \
                                                nativeUInt64,                                                          \
                                                leftValue__->value.nativeObject.nativeUInt64 +                        \
                                                        constOpB->value.nativeObject.nativeUInt64,                    \
                                                leftValue__->type);                                                   \
            }                                                                                                          \
        } else {                                                                                                       \
            destination = plainDestination__;                                                                          \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state, ZR_EXEC_NUMERIC_FALLBACK_ADD, destination, leftValue__, constOpB, "ADD_INT_CONST");       \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUB_INT_BODY()                                                                                         \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                           \
        if (ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type)) {                                     \
            TZrInt64 checkedResult__; \
            CHECK_SUB(opA->value.nativeObject.nativeInt64, opB->value.nativeObject.nativeInt64, &checkedResult__); \
            EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);                                                                    \
        } else {                                                                                                       \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state, ZR_EXEC_NUMERIC_FALLBACK_SUB, destination, opA, opB, "SUB_INT");                           \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUB_INT_BODY_PLAIN_DEST()                                                                              \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        const SZrTypeValue *leftValue__ = FRAME_VALUE_SLOT(A1(instruction));                                               \
        const SZrTypeValue *rightValue__ = FRAME_VALUE_SLOT(B1(instruction));                                              \
        if (ZR_VALUE_IS_TYPE_INT(leftValue__->type) && ZR_VALUE_IS_TYPE_INT(rightValue__->type)) {                    \
            TZrInt64 checkedResult__; \
            CHECK_SUB(leftValue__->value.nativeObject.nativeInt64, rightValue__->value.nativeObject.nativeInt64, &checkedResult__); \
            EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                        \
                                            nativeInt64,                                                               \
                                            checkedResult__,                     \
                                            leftValue__->type);                                                       \
        } else {                                                                                                       \
            destination = plainDestination__;                                                                          \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state, ZR_EXEC_NUMERIC_FALLBACK_SUB, destination, leftValue__, rightValue__, "SUB_INT");          \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUB_INT_CONST_BODY()                                                                                   \
    do {                                                                                                               \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(constOpB->type));                                             \
        if (ZR_VALUE_IS_TYPE_INT(opA->type)) {                                                                         \
            TZrInt64 checkedResult__; \
            CHECK_SUB(opA->value.nativeObject.nativeInt64, constOpB->value.nativeObject.nativeInt64, &checkedResult__); \
            EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);                   \
        } else {                                                                                                       \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state, ZR_EXEC_NUMERIC_FALLBACK_SUB, destination, opA, constOpB, "SUB_INT_CONST");                \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUB_INT_CONST_BODY_PLAIN_DEST()                                                                        \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        const SZrTypeValue *leftValue__ = FRAME_VALUE_SLOT(A1(instruction));                                               \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(constOpB->type));                                             \
        if (ZR_VALUE_IS_TYPE_INT(leftValue__->type)) {                                                                 \
            TZrInt64 checkedResult__; \
            CHECK_SUB(leftValue__->value.nativeObject.nativeInt64, constOpB->value.nativeObject.nativeInt64, &checkedResult__); \
            EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                        \
                                            nativeInt64,                                                               \
                                            checkedResult__,                         \
                                            leftValue__->type);                                                       \
        } else {                                                                                                       \
            destination = plainDestination__;                                                                          \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state, ZR_EXEC_NUMERIC_FALLBACK_SUB, destination, leftValue__, constOpB, "SUB_INT_CONST");       \
        }                                                                                                              \
    } while (0)
#define EXECUTE_TYPED_SIGNED_BINARY_BODY(OP)                                                                           \
    do {                                                                                                               \
        opA = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                                                \
        opB = SIGNED_FRAME_VALUE_SLOT(B1(instruction));                                                                \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type)); \
        TZrInt64 checkedResult__; \
        OP(opA->value.nativeObject.nativeInt64, opB->value.nativeObject.nativeInt64, &checkedResult__); \
        EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);                                                                       \
    } while (0)
#define EXECUTE_TYPED_SIGNED_BINARY_BODY_PLAIN_DEST(OP)                                                                \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = SIGNED_FRAME_VALUE_SLOT(E(instruction));                                    \
        const SZrTypeValue *leftValue__ = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                    \
        const SZrTypeValue *rightValue__ = SIGNED_FRAME_VALUE_SLOT(B1(instruction));                                   \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(leftValue__->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(rightValue__->type)); \
        TZrInt64 checkedResult__; \
        OP(leftValue__->value.nativeObject.nativeInt64, rightValue__->value.nativeObject.nativeInt64, &checkedResult__); \
        EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                            \
                                        nativeInt64,                                                                   \
                                        checkedResult__,                          \
                                        leftValue__->type);                                                            \
    } while (0)
#define EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY(OP)                                                                     \
    do {                                                                                                               \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        opA = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                                                \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(constOpB->type)); \
        TZrInt64 checkedResult__; \
        OP(opA->value.nativeObject.nativeInt64, constOpB->value.nativeObject.nativeInt64, &checkedResult__); \
        EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);                      \
    } while (0)
#define EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY_PLAIN_DEST(OP)                                                          \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = SIGNED_FRAME_VALUE_SLOT(E(instruction));                                    \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        const SZrTypeValue *leftValue__ = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                    \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(leftValue__->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(constOpB->type)); \
        TZrInt64 checkedResult__; \
        OP(leftValue__->value.nativeObject.nativeInt64, constOpB->value.nativeObject.nativeInt64, &checkedResult__); \
        EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                            \
                                        nativeInt64,                                                                   \
                                        checkedResult__,                              \
                                        leftValue__->type);                                                            \
    } while (0)
#define EXECUTE_TYPED_NEG_SIGNED_BODY()                                                                                \
    do {                                                                                                               \
        opA = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                                                \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type));                                           \
        ZR_VALUE_FAST_SET(destination, nativeInt64, ZrCore_Integer_Negate(state, opA->value.nativeObject.nativeInt64), opA->type);                 \
    } while (0)
#define EXECUTE_TYPED_NEG_FLOAT_BODY()                                                                                 \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_FLOAT(opA->type));                                                \
        ZR_VALUE_FAST_SET(destination, nativeDouble, -opA->value.nativeObject.nativeDouble, opA->type);               \
    } while (0)
#define EXECUTE_TYPED_TO_FLOAT_SIGNED_BODY()                                                                           \
    do {                                                                                                               \
        opA = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                                                \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type));                                           \
        ZR_VALUE_FAST_SET(destination,                                                                                 \
                          nativeDouble,                                                                                \
                          (TZrFloat64)opA->value.nativeObject.nativeInt64,                                            \
                          ZR_VALUE_TYPE_DOUBLE);                                                                       \
    } while (0)
#define EXECUTE_TYPED_TO_FLOAT_UNSIGNED_BODY()                                                                         \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type));                                         \
        ZR_VALUE_FAST_SET(destination,                                                                                 \
                          nativeDouble,                                                                                \
                          (TZrFloat64)opA->value.nativeObject.nativeUInt64,                                           \
                          ZR_VALUE_TYPE_DOUBLE);                                                                       \
    } while (0)
#define EXECUTE_TYPED_TO_INT_FLOAT_BODY()                                                                              \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_FLOAT(opA->type));                                                \
        ZR_VALUE_FAST_SET(destination,                                                                                 \
                          nativeInt64,                                                                                 \
                          (TZrInt64)opA->value.nativeObject.nativeDouble,                                             \
                          ZR_VALUE_TYPE_INT64);                                                                        \
    } while (0)
#define EXECUTE_TYPED_TO_INT_UNSIGNED_BODY()                                                                           \
    do {                                                                                                               \
        TZrUInt64 zr_vm_source_scalar__;                                                                               \
        TZrUInt64 zr_vm_unsigned_to_signed_limit__;                                                                    \
        TZrInt64 zr_vm_converted_scalar__;                                                                             \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type));                                         \
        zr_vm_source_scalar__ = opA->value.nativeObject.nativeUInt64;                                                  \
        zr_vm_unsigned_to_signed_limit__ = (TZrUInt64)ZR_TYPE_RANGE_INT64_MAX + (TZrUInt64)1u;                        \
        if (zr_vm_source_scalar__ >= zr_vm_unsigned_to_signed_limit__) {                                               \
            zr_vm_converted_scalar__ = ZR_TYPE_RANGE_INT64_MIN +                                                       \
                                      (TZrInt64)(zr_vm_source_scalar__ - zr_vm_unsigned_to_signed_limit__);            \
        } else {                                                                                                       \
            zr_vm_converted_scalar__ = (TZrInt64)zr_vm_source_scalar__;                                                \
        }                                                                                                              \
        ZR_VALUE_FAST_SET(destination,                                                                                 \
                          nativeInt64,                                                                                 \
                          zr_vm_converted_scalar__,                                                                    \
                          ZR_VALUE_TYPE_INT64);                                                                        \
    } while (0)
#define EXECUTE_TYPED_TO_UINT_FLOAT_BODY()                                                                             \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_FLOAT(opA->type));                                                \
        ZR_VALUE_FAST_SET(destination,                                                                                 \
                          nativeUInt64,                                                                                \
                          (TZrUInt64)opA->value.nativeObject.nativeDouble,                                            \
                          ZR_VALUE_TYPE_UINT64);                                                                       \
    } while (0)
#define EXECUTE_TYPED_TO_UINT_SIGNED_BODY()                                                                            \
    do {                                                                                                               \
        opA = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                                                \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type));                                           \
        ZR_VALUE_FAST_SET(destination,                                                                                 \
                          nativeUInt64,                                                                                \
                          (TZrUInt64)opA->value.nativeObject.nativeInt64,                                             \
                          ZR_VALUE_TYPE_UINT64);                                                                       \
    } while (0)
#define EXECUTE_ADD_SIGNED_LOAD_CONST_BODY()                                                                           \
    do {                                                                                                               \
        TZrUInt16 constantIndex__ = instruction.instruction.operand.operand1[1];                                       \
        const SZrTypeValue *constOpB = CONST(constantIndex__);                                                         \
        EXECUTE_MATERIALIZE_CONSTANT_SLOT(constantIndex__, instruction.instruction.operand.operand0[1]);               \
        opA = SIGNED_FRAME_VALUE_SLOT(instruction.instruction.operand.operand0[0]);                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(constOpB->type)); \
        TZrInt64 checkedResult__; \
        CHECK_ADD(opA->value.nativeObject.nativeInt64, constOpB->value.nativeObject.nativeInt64, &checkedResult__); \
        EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);                       \
    } while (0)
#define EXECUTE_ADD_SIGNED_LOAD_STACK_CONST_BODY()                                                                     \
    do {                                                                                                               \
        TZrUInt16 constantIndex__ = instruction.instruction.operand.operand1[1];                                       \
        const SZrTypeValue *constOpB = CONST(constantIndex__);                                                         \
        EXECUTE_MATERIALIZE_STACK_SLOT(instruction.instruction.operand.operand0[0],                                    \
                                       instruction.instruction.operand.operand0[1]);                                   \
        opA = SIGNED_FRAME_VALUE_SLOT(instruction.instruction.operand.operand0[1]);                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(constOpB->type)); \
        TZrInt64 checkedResult__; \
        CHECK_ADD(opA->value.nativeObject.nativeInt64, constOpB->value.nativeObject.nativeInt64, &checkedResult__); \
        EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);                       \
    } while (0)
#define EXECUTE_ADD_SIGNED_LOAD_STACK_BODY()                                                                           \
    do {                                                                                                               \
        opA = SIGNED_FRAME_VALUE_SLOT(instruction.instruction.operand.operand0[0]);                                     \
        opB = SIGNED_FRAME_VALUE_SLOT(instruction.instruction.operand.operand0[1]);                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type)); \
        TZrInt64 checkedResult__; \
        CHECK_ADD(opA->value.nativeObject.nativeInt64, opB->value.nativeObject.nativeInt64, &checkedResult__); \
        EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);                                                                        \
    } while (0)
#define EXECUTE_ADD_SIGNED_MOD_CONST_BODY()                                                                            \
    do {                                                                                                               \
        const SZrTypeValue *constOpC__ = CONST(instruction.instruction.operand.operand1[1]);                          \
        TZrInt64 divisor__;                                                                                            \
        opA = SIGNED_FRAME_VALUE_SLOT(instruction.instruction.operand.operand0[0]);                                     \
        opB = SIGNED_FRAME_VALUE_SLOT(instruction.instruction.operand.operand0[1]);                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type)); \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(constOpC__->type));                                           \
        divisor__ = constOpC__->value.nativeObject.nativeInt64;                                                        \
        if (ZR_UNLIKELY(divisor__ == 0)) {                                                                             \
            SAVE_STATE(state, callInfo);                                                                               \
            ZrCore_Debug_RunError(state, "modulo by zero");                                                           \
        }                                                                                                              \
        TZrInt64 checkedResult__; \
        CHECK_ADD(opA->value.nativeObject.nativeInt64, opB->value.nativeObject.nativeInt64, &checkedResult__); \
        EXECUTION_STORE_PLAIN_REUSE(                                                                                   \
                nativeInt64,                                                                                           \
                ZrCore_Integer_Modulo(state, checkedResult__, divisor__),               \
                ZR_VALUE_TYPE_INT64);                                                                                  \
    } while (0)
#define EXECUTE_ADD_SIGNED_LOAD_STACK_LOAD_CONST_BODY()                                                                \
    do {                                                                                                               \
        TZrUInt16 constantIndex__ = instruction.instruction.operand.operand1[1];                                       \
        const SZrTypeValue *constOpB = CONST(constantIndex__);                                                         \
        EXECUTE_MATERIALIZE_STACK_SLOT(instruction.instruction.operand.operand0[0],                                    \
                                       instruction.instruction.operand.operand0[1]);                                   \
        EXECUTE_MATERIALIZE_CONSTANT_SLOT(constantIndex__, instruction.instruction.operand.operand0[2]);               \
        opA = SIGNED_FRAME_VALUE_SLOT(instruction.instruction.operand.operand0[1]);                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(constOpB->type)); \
        TZrInt64 checkedResult__; \
        CHECK_ADD(opA->value.nativeObject.nativeInt64, constOpB->value.nativeObject.nativeInt64, &checkedResult__); \
        EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);                       \
    } while (0)
#define EXECUTE_SUB_SIGNED_LOAD_CONST_BODY()                                                                           \
    do {                                                                                                               \
        TZrUInt16 constantIndex__ = instruction.instruction.operand.operand1[1];                                       \
        const SZrTypeValue *constOpB = CONST(constantIndex__);                                                         \
        EXECUTE_MATERIALIZE_CONSTANT_SLOT(constantIndex__, instruction.instruction.operand.operand0[1]);               \
        opA = SIGNED_FRAME_VALUE_SLOT(instruction.instruction.operand.operand0[0]);                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(constOpB->type)); \
        TZrInt64 checkedResult__; \
        CHECK_SUB(opA->value.nativeObject.nativeInt64, constOpB->value.nativeObject.nativeInt64, &checkedResult__); \
        EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);                       \
    } while (0)
#define EXECUTE_SUB_SIGNED_LOAD_STACK_CONST_BODY()                                                                     \
    do {                                                                                                               \
        TZrUInt16 constantIndex__ = instruction.instruction.operand.operand1[1];                                       \
        const SZrTypeValue *constOpB = CONST(constantIndex__);                                                         \
        EXECUTE_MATERIALIZE_STACK_SLOT(instruction.instruction.operand.operand0[0],                                    \
                                       instruction.instruction.operand.operand0[1]);                                   \
        opA = SIGNED_FRAME_VALUE_SLOT(instruction.instruction.operand.operand0[1]);                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(constOpB->type)); \
        TZrInt64 checkedResult__; \
        CHECK_SUB(opA->value.nativeObject.nativeInt64, constOpB->value.nativeObject.nativeInt64, &checkedResult__); \
        EXECUTION_STORE_PLAIN_REUSE(nativeInt64, checkedResult__, opA->type);                       \
    } while (0)
#define EXECUTE_TYPED_UNSIGNED_BINARY_BODY(OP)                                                                         \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_UNSIGNED_INT(opB->type)); \
        ALGORITHM_2(nativeUInt64, OP, opA->type);                                                                      \
    } while (0)
#define EXECUTE_TYPED_UNSIGNED_BINARY_BODY_PLAIN_DEST(OP)                                                              \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        const SZrTypeValue *leftValue__ = FRAME_VALUE_SLOT(A1(instruction));                                               \
        const SZrTypeValue *rightValue__ = FRAME_VALUE_SLOT(B1(instruction));                                              \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(leftValue__->type) &&                                \
                  ZR_VALUE_IS_TYPE_UNSIGNED_INT(rightValue__->type));                                                   \
        EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                            \
                                        nativeUInt64,                                                                  \
                                        leftValue__->value.nativeObject.nativeUInt64 OP                                \
                                                rightValue__->value.nativeObject.nativeUInt64,                         \
                                        leftValue__->type);                                                            \
    } while (0)
#define EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY(OP)                                                                   \
    do {                                                                                                               \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_UNSIGNED_INT(constOpB->type)); \
        ALGORITHM_CONST_2(nativeUInt64, OP, opA->type, constOpB->value.nativeObject.nativeUInt64);                    \
    } while (0)
#define EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY_PLAIN_DEST(OP)                                                        \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        const SZrTypeValue *leftValue__ = FRAME_VALUE_SLOT(A1(instruction));                                               \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(leftValue__->type) &&                                \
                  ZR_VALUE_IS_TYPE_UNSIGNED_INT(constOpB->type));                                                       \
        EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                            \
                                        nativeUInt64,                                                                  \
                                        leftValue__->value.nativeObject.nativeUInt64 OP                                \
                                                constOpB->value.nativeObject.nativeUInt64,                             \
                                        leftValue__->type);                                                            \
    } while (0)
#define EXECUTE_TYPED_EQUALITY_BOOL_BODY(NEGATE)                                                                       \
    do {                                                                                                               \
        TZrBool equalityResult__;                                                                                      \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_BOOL(opA->type) && ZR_VALUE_IS_TYPE_BOOL(opB->type));             \
        equalityResult__ =                                                                                             \
                ((opA->value.nativeObject.nativeBool == opB->value.nativeObject.nativeBool) ? ZR_TRUE : ZR_FALSE) ^  \
                ((NEGATE) ? ZR_TRUE : ZR_FALSE);                                                                       \
        ZR_VALUE_FAST_SET(destination,                                                                                  \
                          nativeBool,                                                                                   \
                          equalityResult__,                                                                             \
                          ZR_VALUE_TYPE_BOOL);                                                                          \
    } while (0)
#define EXECUTE_TYPED_LOGICAL_NOT_BOOL_BODY()                                                                          \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_BOOL(opA->type));                                                 \
        ZR_VALUE_FAST_SET(destination,                                                                                  \
                          nativeBool,                                                                                   \
                          !opA->value.nativeObject.nativeBool,                                                          \
                          ZR_VALUE_TYPE_BOOL);                                                                          \
    } while (0)
#define EXECUTE_TYPED_EQUALITY_SIGNED_BODY(NEGATE)                                                                     \
    do {                                                                                                               \
        TZrBool equalityResult__;                                                                                      \
        opA = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                                                \
        opB = SIGNED_FRAME_VALUE_SLOT(B1(instruction));                                                                \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type)); \
        equalityResult__ =                                                                                             \
                ((opA->value.nativeObject.nativeInt64 == opB->value.nativeObject.nativeInt64) ? ZR_TRUE : ZR_FALSE) ^\
                ((NEGATE) ? ZR_TRUE : ZR_FALSE);                                                                       \
        ZR_VALUE_FAST_SET(destination,                                                                                  \
                          nativeBool,                                                                                   \
                          equalityResult__,                                                                             \
                          ZR_VALUE_TYPE_BOOL);                                                                          \
    } while (0)
#define EXECUTE_TYPED_EQUALITY_SIGNED_CONST_BODY(NEGATE)                                                               \
    do {                                                                                                               \
        TZrBool equalityResult__;                                                                                      \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        opA = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                                                \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(constOpB->type)); \
        equalityResult__ =                                                                                             \
                ((opA->value.nativeObject.nativeInt64 == constOpB->value.nativeObject.nativeInt64) ? ZR_TRUE          \
                                                                                                 : ZR_FALSE) ^        \
                ((NEGATE) ? ZR_TRUE : ZR_FALSE);                                                                       \
        ZR_VALUE_FAST_SET(destination, nativeBool, equalityResult__, ZR_VALUE_TYPE_BOOL);                              \
    } while (0)
#define EXECUTE_TYPED_EQUALITY_UNSIGNED_BODY(NEGATE)                                                                   \
    do {                                                                                                               \
        TZrBool equalityResult__;                                                                                      \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_UNSIGNED_INT(opB->type)); \
        equalityResult__ =                                                                                             \
                ((opA->value.nativeObject.nativeUInt64 == opB->value.nativeObject.nativeUInt64) ?                     \
                         ZR_TRUE : ZR_FALSE) ^                                                                         \
                ((NEGATE) ? ZR_TRUE : ZR_FALSE);                                                                       \
        ZR_VALUE_FAST_SET(destination,                                                                                  \
                          nativeBool,                                                                                   \
                          equalityResult__,                                                                             \
                          ZR_VALUE_TYPE_BOOL);                                                                          \
    } while (0)
#define EXECUTE_TYPED_EQUALITY_FLOAT_BODY(NEGATE)                                                                      \
    do {                                                                                                               \
        TZrBool equalityResult__;                                                                                      \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_FLOAT(opA->type) && ZR_VALUE_IS_TYPE_FLOAT(opB->type));           \
        equalityResult__ =                                                                                             \
                ((opA->value.nativeObject.nativeDouble == opB->value.nativeObject.nativeDouble) ? ZR_TRUE : ZR_FALSE) \
                ^ ((NEGATE) ? ZR_TRUE : ZR_FALSE);                                                                     \
        ZR_VALUE_FAST_SET(destination,                                                                                  \
                          nativeBool,                                                                                   \
                          equalityResult__,                                                                             \
                          ZR_VALUE_TYPE_BOOL);                                                                          \
    } while (0)
#define EXECUTE_TYPED_EQUALITY_STRING_BODY(NEGATE)                                                                     \
    do {                                                                                                               \
        TZrBool equalityResult__;                                                                                      \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                       \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                       \
        EXECUTION_REQUIRE_OPERANDS(opA->type == ZR_VALUE_TYPE_STRING && opB->type == ZR_VALUE_TYPE_STRING &&          \
                                   opA->value.object != ZR_NULL && opB->value.object != ZR_NULL);                       \
        equalityResult__ = execution_string_values_equal_fast(state, opA, opB) ^                                      \
                          ((NEGATE) ? ZR_TRUE : ZR_FALSE);                                                             \
        ZR_VALUE_FAST_SET(destination,                                                                                  \
                          nativeBool,                                                                                   \
                          equalityResult__,                                                                             \
                          ZR_VALUE_TYPE_BOOL);                                                                          \
    } while (0)
#include "execution/execution_signed_multiply.inc"
#include "execution/execution_signed_divide.inc"
#define EXECUTE_MOD_SIGNED_CONST_BODY()                                                                                \
    do {                                                                                                               \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        opA = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                                                \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(constOpB->type));                                             \
        if (ZR_VALUE_IS_TYPE_INT(opA->type)) {                                                                         \
            TZrInt64 divisor = constOpB->value.nativeObject.nativeInt64;                                               \
            if (ZR_UNLIKELY(divisor == 0)) {                                                                           \
                SAVE_STATE(state, callInfo);                                                                           \
                ZrCore_Debug_RunError(state, "modulo by zero");                                                        \
            }                                                                                                          \
            if (ZR_UNLIKELY(divisor < 0)) {                                                                            \
                divisor = -divisor;                                                                                    \
            }                                                                                                          \
            ALGORITHM_CONST_2(nativeInt64, %, ZR_VALUE_TYPE_INT64, divisor);                                          \
        } else {                                                                                                       \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state,                                                                                             \
                    ZR_EXEC_NUMERIC_FALLBACK_MOD,                                                                      \
                    destination,                                                                                       \
                    opA,                                                                                               \
                    constOpB,                                                                                          \
                    "MOD_SIGNED_CONST");                                                                               \
        }                                                                                                              \
    } while (0)
#define EXECUTE_MOD_SIGNED_CONST_BODY_PLAIN_DEST()                                                                     \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = SIGNED_FRAME_VALUE_SLOT(E(instruction));                                    \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        const SZrTypeValue *leftValue__ = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                    \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(constOpB->type));                                             \
        if (ZR_VALUE_IS_TYPE_INT(leftValue__->type)) {                                                                 \
            TZrInt64 divisor = constOpB->value.nativeObject.nativeInt64;                                               \
            if (ZR_UNLIKELY(divisor == 0)) {                                                                           \
                SAVE_STATE(state, callInfo);                                                                           \
                ZrCore_Debug_RunError(state, "modulo by zero");                                                        \
            }                                                                                                          \
            if (ZR_UNLIKELY(divisor < 0)) {                                                                            \
                divisor = -divisor;                                                                                    \
            }                                                                                                          \
            EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                        \
                                            nativeInt64,                                                               \
                                            leftValue__->value.nativeObject.nativeInt64 % divisor,                    \
                                            ZR_VALUE_TYPE_INT64);                                                     \
        } else {                                                                                                       \
            destination = plainDestination__;                                                                          \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state,                                                                                             \
                    ZR_EXEC_NUMERIC_FALLBACK_MOD,                                                                      \
                    destination,                                                                                       \
                    leftValue__,                                                                                       \
                    constOpB,                                                                                          \
                    "MOD_SIGNED_CONST");                                                                               \
        }                                                                                                              \
    } while (0)
#define EXECUTE_MOD_SIGNED_LOAD_CONST_BODY()                                                                           \
    do {                                                                                                               \
        TZrUInt16 constantIndex__ = instruction.instruction.operand.operand1[1];                                       \
        const SZrTypeValue *constOpB = CONST(constantIndex__);                                                         \
        EXECUTE_MATERIALIZE_CONSTANT_SLOT(constantIndex__, instruction.instruction.operand.operand0[1]);               \
        opA = SIGNED_FRAME_VALUE_SLOT(instruction.instruction.operand.operand0[0]);                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(constOpB->type));                                             \
        if (ZR_VALUE_IS_TYPE_INT(opA->type)) {                                                                         \
            TZrInt64 divisor = constOpB->value.nativeObject.nativeInt64;                                               \
            if (ZR_UNLIKELY(divisor == 0)) {                                                                           \
                SAVE_STATE(state, callInfo);                                                                           \
                ZrCore_Debug_RunError(state, "modulo by zero");                                                        \
            }                                                                                                          \
            if (ZR_UNLIKELY(divisor < 0)) {                                                                            \
                divisor = -divisor;                                                                                    \
            }                                                                                                          \
            ALGORITHM_CONST_2(nativeInt64, %, ZR_VALUE_TYPE_INT64, divisor);                                          \
        } else {                                                                                                       \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state,                                                                                             \
                    ZR_EXEC_NUMERIC_FALLBACK_MOD,                                                                      \
                    destination,                                                                                       \
                    opA,                                                                                               \
                    constOpB,                                                                                          \
                    "MOD_SIGNED_LOAD_CONST");                                                                          \
        }                                                                                                              \
    } while (0)
#define EXECUTE_MOD_SIGNED_LOAD_STACK_CONST_BODY()                                                                     \
    do {                                                                                                               \
        TZrUInt16 constantIndex__ = instruction.instruction.operand.operand1[1];                                       \
        const SZrTypeValue *constOpB = CONST(constantIndex__);                                                         \
        EXECUTE_MATERIALIZE_STACK_SLOT(instruction.instruction.operand.operand0[0],                                    \
                                       instruction.instruction.operand.operand0[1]);                                   \
        opA = SIGNED_FRAME_VALUE_SLOT(instruction.instruction.operand.operand0[1]);                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(constOpB->type));                                             \
        if (ZR_VALUE_IS_TYPE_INT(opA->type)) {                                                                         \
            TZrInt64 divisor = constOpB->value.nativeObject.nativeInt64;                                               \
            if (ZR_UNLIKELY(divisor == 0)) {                                                                           \
                SAVE_STATE(state, callInfo);                                                                           \
                ZrCore_Debug_RunError(state, "modulo by zero");                                                        \
            }                                                                                                          \
            if (ZR_UNLIKELY(divisor < 0)) {                                                                            \
                divisor = -divisor;                                                                                    \
            }                                                                                                          \
            ALGORITHM_CONST_2(nativeInt64, %, ZR_VALUE_TYPE_INT64, divisor);                                          \
        } else {                                                                                                       \
            execution_try_binary_numeric_float_fallback_or_raise(                                                      \
                    state,                                                                                             \
                    ZR_EXEC_NUMERIC_FALLBACK_MOD,                                                                      \
                    destination,                                                                                       \
                    opA,                                                                                               \
                    constOpB,                                                                                          \
                    "MOD_SIGNED_LOAD_STACK_CONST");                                                                    \
        }                                                                                                              \
    } while (0)
#define EXECUTE_MUL_UNSIGNED_CONST_BODY()                                                                              \
    do {                                                                                                               \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                           \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_UNSIGNED_INT(constOpB->type)); \
        ALGORITHM_CONST_2(nativeUInt64, *, opA->type, constOpB->value.nativeObject.nativeUInt64);                     \
    } while (0)
#define EXECUTE_MUL_UNSIGNED_CONST_BODY_PLAIN_DEST()                                                                   \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        const SZrTypeValue *leftValue__ = FRAME_VALUE_SLOT(A1(instruction));                                               \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(leftValue__->type) &&                                \
                  ZR_VALUE_IS_TYPE_UNSIGNED_INT(constOpB->type));                                                       \
        EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                            \
                                        nativeUInt64,                                                                  \
                                        leftValue__->value.nativeObject.nativeUInt64 *                                 \
                                                constOpB->value.nativeObject.nativeUInt64,                             \
                                        leftValue__->type);                                                            \
    } while (0)
#define EXECUTE_DIV_UNSIGNED_CONST_BODY()                                                                              \
    do {                                                                                                               \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                           \
        TZrUInt64 divisor;                                                                                             \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_UNSIGNED_INT(constOpB->type)); \
        divisor = constOpB->value.nativeObject.nativeUInt64;                                                           \
        if (ZR_UNLIKELY(divisor == 0)) {                                                                               \
            SAVE_STATE(state, callInfo);                                                                               \
            ZrCore_Debug_RunError(state, "divide by zero");                                                            \
        }                                                                                                              \
        ALGORITHM_CONST_2(nativeUInt64, /, opA->type, divisor);                                                        \
    } while (0)
#define EXECUTE_DIV_UNSIGNED_CONST_BODY_PLAIN_DEST()                                                                   \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        const SZrTypeValue *leftValue__ = FRAME_VALUE_SLOT(A1(instruction));                                               \
        TZrUInt64 divisor;                                                                                             \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(leftValue__->type) &&                                \
                  ZR_VALUE_IS_TYPE_UNSIGNED_INT(constOpB->type));                                                       \
        divisor = constOpB->value.nativeObject.nativeUInt64;                                                           \
        if (ZR_UNLIKELY(divisor == 0)) {                                                                               \
            SAVE_STATE(state, callInfo);                                                                               \
            ZrCore_Debug_RunError(state, "divide by zero");                                                            \
        }                                                                                                              \
        EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                            \
                                        nativeUInt64,                                                                  \
                                        leftValue__->value.nativeObject.nativeUInt64 / divisor,                        \
                                        leftValue__->type);                                                            \
    } while (0)
#define EXECUTE_MOD_UNSIGNED_CONST_BODY()                                                                              \
    do {                                                                                                               \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                           \
        TZrUInt64 divisor;                                                                                             \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_UNSIGNED_INT(constOpB->type)); \
        divisor = constOpB->value.nativeObject.nativeUInt64;                                                           \
        if (ZR_UNLIKELY(divisor == 0)) {                                                                               \
            SAVE_STATE(state, callInfo);                                                                               \
            ZrCore_Debug_RunError(state, "modulo by zero");                                                            \
        }                                                                                                              \
        ALGORITHM_CONST_2(nativeUInt64, %, opA->type, divisor);                                                        \
    } while (0)
#define EXECUTE_MOD_UNSIGNED_CONST_BODY_PLAIN_DEST()                                                                   \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        const SZrTypeValue *constOpB = CONST(B1(instruction));                                                         \
        const SZrTypeValue *leftValue__ = FRAME_VALUE_SLOT(A1(instruction));                                               \
        TZrUInt64 divisor;                                                                                             \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(leftValue__->type) &&                                \
                  ZR_VALUE_IS_TYPE_UNSIGNED_INT(constOpB->type));                                                       \
        divisor = constOpB->value.nativeObject.nativeUInt64;                                                           \
        if (ZR_UNLIKELY(divisor == 0)) {                                                                               \
            SAVE_STATE(state, callInfo);                                                                               \
            ZrCore_Debug_RunError(state, "modulo by zero");                                                            \
        }                                                                                                              \
        EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,                                                            \
                                        nativeUInt64,                                                                  \
                                        leftValue__->value.nativeObject.nativeUInt64 % divisor,                        \
                                        leftValue__->type);                                                            \
    } while (0)
#define EXECUTE_LOGICAL_LESS_EQUAL_SIGNED_BODY()                                                                       \
    do {                                                                                                               \
        opA = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                                                \
        opB = SIGNED_FRAME_VALUE_SLOT(B1(instruction));                                                                \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type));               \
        ALGORITHM_CVT_2(nativeBool, nativeInt64, <=, ZR_VALUE_TYPE_BOOL);                                             \
    } while (0)
#define EXECUTE_JUMP_IF_GREATER_SIGNED_BODY(JUMP_IMPL, CALL_INFO)                                                     \
    do {                                                                                                               \
        const SZrTypeValue *leftValue__ = SIGNED_FRAME_VALUE_SLOT(E(instruction));                                     \
        const SZrTypeValue *rightValue__ = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                   \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(leftValue__->type) && ZR_VALUE_IS_TYPE_INT(rightValue__->type)); \
        if (leftValue__->value.nativeObject.nativeInt64 > rightValue__->value.nativeObject.nativeInt64) {             \
            JUMP_IMPL(CALL_INFO, instruction, 0);                                                                      \
        }                                                                                                              \
    } while (0)
#define EXECUTE_JUMP_IF_LESS_EQUAL_SIGNED_BODY(JUMP_IMPL, CALL_INFO)                                                  \
    do {                                                                                                               \
        const SZrTypeValue *leftValue__ = SIGNED_FRAME_VALUE_SLOT(E(instruction));                                     \
        const SZrTypeValue *rightValue__ = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                   \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(leftValue__->type) && ZR_VALUE_IS_TYPE_INT(rightValue__->type)); \
        if (leftValue__->value.nativeObject.nativeInt64 <= rightValue__->value.nativeObject.nativeInt64) {            \
            JUMP_IMPL(CALL_INFO, instruction, 0);                                                                      \
        }                                                                                                              \
    } while (0)
#define EXECUTE_JUMP_IF_NOT_EQUAL_SIGNED_BODY(JUMP_IMPL, CALL_INFO)                                                   \
    do {                                                                                                               \
        const SZrTypeValue *leftValue__ = SIGNED_FRAME_VALUE_SLOT(E(instruction));                                     \
        const SZrTypeValue *rightValue__ = SIGNED_FRAME_VALUE_SLOT(A1(instruction));                                   \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(leftValue__->type) &&                                  \
                  ZR_VALUE_IS_TYPE_SIGNED_INT(rightValue__->type));                                                    \
        if (leftValue__->value.nativeObject.nativeInt64 != rightValue__->value.nativeObject.nativeInt64) {             \
            JUMP_IMPL(CALL_INFO, instruction, 0);                                                                      \
        }                                                                                                              \
    } while (0)
#define EXECUTE_JUMP_IF_NOT_EQUAL_SIGNED_CONST_BODY(JUMP_IMPL, CALL_INFO)                                             \
    do {                                                                                                               \
        const SZrTypeValue *leftValue__ = SIGNED_FRAME_VALUE_SLOT(E(instruction));                                     \
        const SZrTypeValue *constValue__ = CONST(A1(instruction));                                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(leftValue__->type) &&                                  \
                  ZR_VALUE_IS_TYPE_SIGNED_INT(constValue__->type));                                                    \
        if (leftValue__->value.nativeObject.nativeInt64 != constValue__->value.nativeObject.nativeInt64) {             \
            JUMP_IMPL(CALL_INFO, instruction, 0);                                                                      \
        }                                                                                                              \
    } while (0)
#define EXECUTE_JUMP_IF_GREATER_EQUAL_SIGNED_CONST_BODY(JUMP_IMPL, CALL_INFO)                                             \
    do {                                                                                                               \
        const SZrTypeValue *leftValue__ = SIGNED_FRAME_VALUE_SLOT(E(instruction));                                     \
        const SZrTypeValue *constValue__ = CONST(A1(instruction));                                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(leftValue__->type) &&                                  \
                  ZR_VALUE_IS_TYPE_SIGNED_INT(constValue__->type));                                                    \
        if (leftValue__->value.nativeObject.nativeInt64 >= constValue__->value.nativeObject.nativeInt64) {             \
            JUMP_IMPL(CALL_INFO, instruction, 0);                                                                      \
        }                                                                                                              \
    } while (0)
#define EXECUTE_JUMP_IF_GREATER_SIGNED_CONST_BODY(JUMP_IMPL, CALL_INFO)                                             \
    do {                                                                                                               \
        const SZrTypeValue *leftValue__ = SIGNED_FRAME_VALUE_SLOT(E(instruction));                                     \
        const SZrTypeValue *constValue__ = CONST(A1(instruction));                                                     \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(leftValue__->type) &&                                  \
                  ZR_VALUE_IS_TYPE_SIGNED_INT(constValue__->type));                                                    \
        if (leftValue__->value.nativeObject.nativeInt64 > constValue__->value.nativeObject.nativeInt64) {             \
            JUMP_IMPL(CALL_INFO, instruction, 0);                                                                      \
        }                                                                                                              \
    } while (0)
#define EXECUTE_JUMP_IF_NULL_BODY(JUMP_IMPL, CALL_INFO)                                                               \
    do {                                                                                                               \
        const SZrTypeValue *value__ = FRAME_VALUE_SLOT(E(instruction));                                                \
        if (ZR_VALUE_IS_TYPE_NULL(value__->type)) {                                                                    \
            JUMP_IMPL(CALL_INFO, instruction, 0);                                                                      \
        }                                                                                                              \
    } while (0)
#define EXECUTE_JUMP_IF_BOOL_FALSE_BODY(JUMP_IMPL, CALL_INFO)                                                         \
    do {                                                                                                               \
        const SZrTypeValue *conditionValue__ = FRAME_VALUE_SLOT(E(instruction));                                       \
        EXECUTION_REQUIRE_OPERANDS(conditionValue__ != ZR_NULL && ZR_VALUE_IS_TYPE_BOOL(conditionValue__->type));     \
        if (!conditionValue__->value.nativeObject.nativeBool) {                                                        \
            JUMP_IMPL(CALL_INFO, instruction, 0);                                                                      \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_ARRAY_BIND_ITEMS_BODY()                                                                          \
    do {                                                                                                               \
        SZrTypeValue *itemsDestination__ = FRAME_VALUE_SLOT(E(instruction));                                            \
        SZrTypeValue *receiverValue__ = FRAME_VALUE_SLOT(A2(instruction));                                                  \
        SZrObject *itemsObject__ = ZR_NULL;                                                                             \
        EXECUTION_REQUIRE_OPERANDS(E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG);                                    \
        if (ZR_UNLIKELY(!zr_super_array_try_resolve_items_cached_only_assume_fast(                                      \
                    state, receiverValue__, ZR_NULL, &itemsObject__) &&                                                 \
                !ZrCore_Object_SuperArrayResolveItemsAssumeFastSlow(                                                    \
                        state, receiverValue__, ZR_NULL, &itemsObject__))) {                                            \
            ZrCore_Debug_RunError(state, "SUPER_ARRAY_BIND_ITEMS: receiver must be an array-like object");             \
        } else {                                                                                                       \
            UPDATE_BASE(callInfo);                                                                                    \
            itemsDestination__ = FRAME_VALUE_SLOT(E(instruction));                                                     \
            execution_prepare_destination_for_direct_store_no_profile(state, itemsDestination__);                       \
            ZrCore_Value_InitAsRawObject(state, itemsDestination__, ZR_CAST_RAW_OBJECT_AS_SUPER(itemsObject__));        \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_ARRAY_GET_INT_BODY()                                                                             \
    do {                                                                                                               \
        SZrTypeValue stableResult__;                                                                                   \
        TZrBool inlineStructDestination__ =                                                                            \
                (TZrBool)execution_frame_slot_is_inline_struct_destination(currentFunction, E(instruction));           \
        SZrTypeValue *resultValue = inlineStructDestination__ ? &stableResult__ : FRAME_VALUE_SLOT(E(instruction));   \
        SZrTypeValue *receiverValue = FRAME_VALUE_SLOT(A1(instruction));                                                   \
        const SZrTypeValue *indexValue = FRAME_VALUE_SLOT(B1(instruction));                                                \
        EXECUTION_REQUIRE_OPERANDS(E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG);                                    \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(indexValue->type));                                    \
        if (inlineStructDestination__) {                                                                               \
            ZrCore_Value_ResetAsNullNoProfile(&stableResult__);                                                        \
        }                                                                                                              \
        if (ZR_UNLIKELY(!ZrCore_Object_SuperArrayGetIntByValueInlineAssumeFast(                                        \
                    state,                                                                                              \
                    receiverValue,                                                                                      \
                    indexValue->value.nativeObject.nativeInt64,                                                         \
                    resultValue))) {                                                                                    \
            ZrCore_Debug_RunError(state,                                                                               \
                                  "SUPER_ARRAY_GET_INT: receiver must be an array-like object with int index");       \
        } else if (inlineStructDestination__ &&                                                                        \
                   !execution_store_result_to_inline_struct_destination_if_needed(                                     \
                           state, currentFunction, base, E(instruction), &stableResult__)) {                          \
            execution_copy_value_fast(                                                                                 \
                    state, FRAME_VALUE_SLOT(E(instruction)), &stableResult__, profileRuntime, recordHelpers);         \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_ARRAY_GET_INT_ITEMS_BODY()                                                                       \
    do {                                                                                                               \
        SZrTypeValue stableResult__;                                                                                   \
        TZrBool inlineStructDestination__ =                                                                            \
                (TZrBool)execution_frame_slot_is_inline_struct_destination(currentFunction, E(instruction));           \
        SZrTypeValue *resultValue__ = inlineStructDestination__ ? &stableResult__ : FRAME_VALUE_SLOT(E(instruction)); \
        const SZrTypeValue *itemsValue__ = FRAME_VALUE_SLOT(A1(instruction));                                               \
        const SZrTypeValue *indexValue__ = FRAME_VALUE_SLOT(B1(instruction));                                              \
        SZrObject *itemsObject__;                                                                                       \
        EXECUTION_REQUIRE_OPERANDS(E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG);                                    \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(indexValue__->type));                                  \
        if (inlineStructDestination__) {                                                                               \
            ZrCore_Value_ResetAsNullNoProfile(&stableResult__);                                                        \
        }                                                                                                              \
        EXECUTION_REQUIRE_OPERANDS(zr_super_array_items_object_from_value_assume_fast(                                \
                state, itemsValue__, &itemsObject__));                                                                 \
        zr_super_array_get_from_items_object_assume_fast(                                                               \
                state, itemsObject__, indexValue__->value.nativeObject.nativeInt64, resultValue__);                     \
        if (inlineStructDestination__ &&                                                                               \
            !execution_store_result_to_inline_struct_destination_if_needed(                                             \
                    state, currentFunction, base, E(instruction), &stableResult__)) {                                  \
            execution_copy_value_fast(                                                                                 \
                    state, FRAME_VALUE_SLOT(E(instruction)), &stableResult__, profileRuntime, recordHelpers);          \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_ARRAY_GET_INT_PLAIN_DEST_BODY_TO(RESULT_VALUE)                                                   \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = (RESULT_VALUE);                                                             \
        SZrTypeValue *receiverValue__ = FRAME_VALUE_SLOT(A1(instruction));                                                 \
        const SZrTypeValue *indexValue__ = FRAME_VALUE_SLOT(B1(instruction));                                              \
        SZrObject *itemsObject__ = ZR_NULL;                                                                            \
        TZrInt64 indexInt__ = indexValue__->value.nativeObject.nativeInt64;                                            \
        EXECUTION_REQUIRE_OPERANDS(E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG);                                    \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(indexValue__->type));                                  \
        EXECUTION_REQUIRE_OPERANDS(zr_super_array_value_can_overwrite_without_release(plainDestination__));           \
        EXECUTION_REQUIRE_OPERANDS(zr_super_array_value_is_normalized_plain(plainDestination__));                     \
        if (ZR_LIKELY(zr_super_array_try_resolve_items_cached_only_assume_fast(                                        \
                    state, receiverValue__, ZR_NULL, &itemsObject__))) {                                               \
            zr_super_array_store_plain_get_from_items_object_assume_fast(                                              \
                    state, itemsObject__, (TZrUInt64)indexInt__, plainDestination__);                                  \
        } else if (ZR_UNLIKELY(!ZrCore_Object_SuperArrayGetIntByValueInlineAssumeFastPlainDestination(                 \
                                   state, receiverValue__, indexInt__, plainDestination__))) {                        \
            ZrCore_Debug_RunError(state,                                                                               \
                                  "SUPER_ARRAY_GET_INT: receiver must be an array-like object with int index");       \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_ARRAY_GET_INT_PLAIN_DEST_BODY()                                                                  \
    EXECUTE_SUPER_ARRAY_GET_INT_PLAIN_DEST_BODY_TO(FRAME_VALUE_SLOT(E(instruction)))
#define EXECUTE_SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST_BODY()                                                            \
    do {                                                                                                               \
        SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));                                            \
        const SZrTypeValue *itemsValue__ = FRAME_VALUE_SLOT(A1(instruction));                                               \
        const SZrTypeValue *indexValue__ = FRAME_VALUE_SLOT(B1(instruction));                                              \
        SZrObject *itemsObject__;                                                                                       \
        TZrInt64 indexInt__ = indexValue__->value.nativeObject.nativeInt64;                                             \
        EXECUTION_REQUIRE_OPERANDS(E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG);                                    \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(indexValue__->type));                                  \
        EXECUTION_REQUIRE_OPERANDS(zr_super_array_value_can_overwrite_without_release(plainDestination__));           \
        EXECUTION_REQUIRE_OPERANDS(zr_super_array_value_is_normalized_plain(plainDestination__));                     \
        EXECUTION_REQUIRE_OPERANDS(zr_super_array_items_object_from_value_assume_fast(                                \
                state, itemsValue__, &itemsObject__));                                                                 \
        zr_super_array_store_plain_get_from_items_object_assume_fast(                                                   \
                state, itemsObject__, (TZrUInt64)indexInt__, plainDestination__);                                       \
    } while (0)
#define EXECUTE_SUPER_ARRAY_SET_INT_BODY()                                                                             \
    do {                                                                                                               \
        SZrTypeValue *receiverValue = FRAME_VALUE_SLOT(A1(instruction));                                                   \
        const SZrTypeValue *indexValue = FRAME_VALUE_SLOT(B1(instruction));                                                \
        const SZrTypeValue *storedValue = FRAME_VALUE_SLOT(E(instruction));                                            \
        EXECUTION_REQUIRE_OPERANDS(E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG);                                    \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(indexValue->type));                                    \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(storedValue->type));                                   \
        if (ZR_UNLIKELY(!ZrCore_Object_SuperArraySetIntByValueInlineAssumeFast(                                        \
                    state,                                                                                              \
                    receiverValue,                                                                                      \
                    indexValue->value.nativeObject.nativeInt64,                                                         \
                    storedValue->value.nativeObject.nativeInt64))) {                                                    \
            ZrCore_Debug_RunError(state,                                                                               \
                                  "SUPER_ARRAY_SET_INT: receiver must be an array-like object with int index");       \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_ARRAY_SET_INT_ITEMS_BODY()                                                                       \
    do {                                                                                                               \
        const SZrTypeValue *itemsValue__ = FRAME_VALUE_SLOT(A1(instruction));                                               \
        const SZrTypeValue *indexValue__ = FRAME_VALUE_SLOT(B1(instruction));                                              \
        const SZrTypeValue *storedValue__ = FRAME_VALUE_SLOT(E(instruction));                                           \
        SZrObject *itemsObject__;                                                                                       \
        EXECUTION_REQUIRE_OPERANDS(E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG);                                    \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(indexValue__->type));                                  \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(storedValue__->type));                                 \
        EXECUTION_REQUIRE_OPERANDS(zr_super_array_items_object_from_value_assume_fast(                                \
                state, itemsValue__, &itemsObject__));                                                                 \
        zr_super_array_set_int_in_bound_items_object_assume_fast(                                                       \
                state,                                                                                                  \
                itemsObject__,                                                                                          \
                indexValue__->value.nativeObject.nativeInt64,                                                           \
                storedValue__->value.nativeObject.nativeInt64);                                                         \
    } while (0)
#define EXECUTE_SUPER_ARRAY_ADD_INT_BODY()                                                                             \
    do {                                                                                                               \
        opA = FRAME_VALUE_SLOT(A1(instruction));                                                                           \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                           \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type));                                           \
        if (ZR_UNLIKELY(!(E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG                                               \
                                  ? ZrCore_Object_SuperArrayAddIntDiscardResultAssumeFast(state, opA, opB)            \
                                  : ZrCore_Object_SuperArrayAddIntAssumeFast(state, opA, opB, destination)))) {       \
            ZrCore_Debug_RunError(state,                                                                               \
                                  "SUPER_ARRAY_ADD_INT: receiver must be an array-like object with int payload");     \
        }                                                                                                              \
    } while (0)
#define EXECUTE_SUPER_ARRAY_ADD_INT4_BODY()                                                                            \
    do {                                                                                                               \
        SZrTypeValue *receiverValues__[4] = {                                                                          \
            FRAME_VALUE_SLOT(A1(instruction)),                                                                         \
            FRAME_VALUE_SLOT(A1(instruction) + 1),                                                                     \
            FRAME_VALUE_SLOT(A1(instruction) + 2),                                                                     \
            FRAME_VALUE_SLOT(A1(instruction) + 3)                                                                      \
        };                                                                                                             \
        opB = FRAME_VALUE_SLOT(B1(instruction));                                                                           \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type));                                           \
        if (ZR_UNLIKELY(!ZrCore_Object_SuperArrayAddInt4ValuesAssumeFast(                                              \
                    state, receiverValues__, opB->value.nativeObject.nativeInt64))) {                                  \
            ZrCore_Debug_RunError(state,                                                                               \
                                  "SUPER_ARRAY_ADD_INT4: receiver must be an array-like object with int payload");    \
        }                                                                                                              \
        UPDATE_BASE(callInfo);                                                                                         \
    } while (0)
#define EXECUTE_SUPER_ARRAY_ADD_INT4_CONST_BODY()                                                                      \
    do {                                                                                                               \
        SZrTypeValue *receiverValues__[4] = {                                                                          \
            FRAME_VALUE_SLOT(A1(instruction)),                                                                         \
            FRAME_VALUE_SLOT(A1(instruction) + 1),                                                                     \
            FRAME_VALUE_SLOT(A1(instruction) + 2),                                                                     \
            FRAME_VALUE_SLOT(A1(instruction) + 3)                                                                      \
        };                                                                                                             \
        const SZrTypeValue *constantValue = CONST(B1(instruction));                                                    \
        EXECUTION_REQUIRE_OPERANDS(constantValue != ZR_NULL);                                                         \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(constantValue->type));                                 \
        if (ZR_UNLIKELY(!ZrCore_Object_SuperArrayAddInt4ValuesAssumeFast(                                              \
                    state, receiverValues__, constantValue->value.nativeObject.nativeInt64))) {                        \
            ZrCore_Debug_RunError(state,                                                                               \
                                  "SUPER_ARRAY_ADD_INT4_CONST: receiver must be an array-like object with int payload"); \
        }                                                                                                              \
        UPDATE_BASE(callInfo);                                                                                         \
    } while (0)
#define EXECUTE_SUPER_ARRAY_FILL_INT4_CONST_BODY()                                                                     \
    do {                                                                                                               \
        SZrTypeValue *receiverValues__[4] = {                                                                          \
            FRAME_VALUE_SLOT(A1(instruction)),                                                                         \
            FRAME_VALUE_SLOT(A1(instruction) + 1),                                                                     \
            FRAME_VALUE_SLOT(A1(instruction) + 2),                                                                     \
            FRAME_VALUE_SLOT(A1(instruction) + 3)                                                                      \
        };                                                                                                             \
        const SZrTypeValue *countValue = FRAME_VALUE_SLOT(B1(instruction));                                                \
        const SZrTypeValue *constantValue = CONST(E(instruction));                                                     \
        EXECUTION_REQUIRE_OPERANDS(countValue != ZR_NULL);                                                            \
        EXECUTION_REQUIRE_OPERANDS(constantValue != ZR_NULL);                                                         \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(countValue->type));                                    \
        EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(constantValue->type));                                 \
        if (ZR_UNLIKELY(!ZrCore_Object_SuperArrayFillInt4ValuesAssumeFast(                                             \
                    state,                                                                                              \
                    receiverValues__,                                                                                   \
                    countValue->value.nativeObject.nativeInt64,                                                         \
                    constantValue->value.nativeObject.nativeInt64))) {                                                  \
            ZrCore_Debug_RunError(state,                                                                               \
                                  "SUPER_ARRAY_FILL_INT4_CONST: receiver must be an array-like object with int repeat count and int payload"); \
        }                                                                                                              \
        UPDATE_BASE(callInfo);                                                                                         \
    } while (0)

#define UPDATE_TRAP(CALL_INFO)                                                                                         \
    do {                                                                                                               \
        trap = (CALL_INFO)->context.context.trap;                                                                      \
        UPDATE_FAST_DISPATCH_MODE();                                                                                   \
    } while (0)
#define UPDATE_TRAP_FAST(CALL_INFO)                                                                                    \
    do {                                                                                                               \
        trap = (CALL_INFO)->context.context.trap;                                                                      \
        if (ZR_UNLIKELY(trap != ZR_DEBUG_SIGNAL_NONE)) {                                                               \
            fastDispatchMode = ZR_FALSE;                                                                               \
        }                                                                                                              \
    } while (0)
#define UPDATE_BASE(CALL_INFO)                                                                                        \
    do {                                                                                                               \
        execution_admission_refresh(&admission, state);                                                               \
        base = (CALL_INFO)->functionBase.valuePointer + 1;                                                            \
        packedDirectValueBase =                                                                                       \
                (CALL_INFO)->functionBase.valuePointer == frameFunctionBase                                            \
                        ? execution_packed_direct_value_frame_base(                                                    \
                                  currentFunction, base)                                                               \
                        : ZR_NULL;                                                                                     \
    } while (0)
#define UPDATE_STACK(CALL_INFO)                                                                                        \
    {                                                                                                                  \
        UPDATE_BASE(CALL_INFO);                                                                                        \
    }
#define SAVE_PC(STATE, CALL_INFO) (execution_admission_suspend(&admission), \
                                         (CALL_INFO)->context.context.programCounter = programCounter)
/* Poll promptly under allocation pressure, and let incremental sweeping keep
 * pace even when more than one object is allocated per bytecode instruction. */
#define EXECUTION_POLL_AFTER_ALLOCATION()                                                                          \
    do {                                                                                                          \
        SZrGarbageCollector *gc__ = state->global->garbageCollector;                                                \
        if (!gc__->stopGcFlag && (ZrCore_GarbageCollector_IsSweeping(state->global) ||                               \
            (ZrCore_GarbageCollector_GetDebtSpace(gc__) >= (TZrMemoryOffset)(                                       \
                    gc__->gcMode == ZR_GARBAGE_COLLECT_MODE_GENERATIONAL && !gc__->concurrentMajorActive &&        \
                    gc__->nextStepDebtBytes != 0u ? gc__->nextStepDebtBytes :                                       \
                    ((TZrUInt64)1u << ZR_GARBAGE_COLLECT_STEP_LOG2_SIZE)) &&                                        \
             !ZrCore_GarbageCollector_IsWaitingForGrowth(state->global))))                                         \
        {                                                                                                         \
            execution_admission_suspend(&admission);                                                               \
            admission.mutatorRemaining = 0u;                                                                      \
        }                                                                                                         \
    } while (0)
#define EXECUTION_MUTATOR_POLL_BEFORE_FETCH(N)                                                                         \
    do {                                                                                                               \
        if (ZR_UNLIKELY(untilBoundary == 0u)) {                                                                        \
            EZrExecutionFetchBoundary boundary__ = execution_cross_fetch_boundary(                                     \
                    &admission, &executionContext, state, frameFunction, programCounter + (N), &ret);                  \
            if (boundary__ == ZR_EXECUTION_FETCH_RELOAD) goto LZrReturning;                                            \
            if (boundary__ == ZR_EXECUTION_FETCH_STOP) goto LZrExecutionDone;                                          \
        }                                                                                                              \
        --untilBoundary;                                                                                               \
    } while (0)
#define SAVE_STATE(STATE, CALL_INFO)                                                                                   \
    (SAVE_PC(STATE, CALL_INFO), ((STATE)->stackTop.valuePointer = (CALL_INFO)->functionTop.valuePointer))
    // MODIFIABLE: ERROR & STACK & HOOK
#define PROTECT_ESH(STATE, CALL_INFO, EXP)                                                                             \
    do {                                                                                                               \
        ZrCore_Profile_RecordSlowPathCurrent(ZR_PROFILE_SLOWPATH_PROTECT_ESH);                                        \
        SAVE_PC(STATE, CALL_INFO);                                                                                     \
        (STATE)->stackTop.valuePointer = (CALL_INFO)->functionTop.valuePointer;                                        \
        EXP;                                                                                                           \
        UPDATE_BASE(CALL_INFO);                                                                                        \
        UPDATE_TRAP(CALL_INFO);                                                                                        \
    } while (0)
#define PROTECT_EH(STATE, CALL_INFO, EXP)                                                                              \
    do {                                                                                                               \
        ZrCore_Profile_RecordSlowPathCurrent(ZR_PROFILE_SLOWPATH_PROTECT_EH);                                         \
        SAVE_PC(STATE, CALL_INFO);                                                                                     \
        EXP;                                                                                                           \
        UPDATE_BASE(CALL_INFO);                                                                                        \
        UPDATE_TRAP(CALL_INFO);                                                                                        \
    } while (0)
#define PROTECT_E(STATE, CALL_INFO, EXP)                                                                               \
    do {                                                                                                               \
        ZrCore_Profile_RecordSlowPathCurrent(ZR_PROFILE_SLOWPATH_PROTECT_E);                                          \
        SAVE_PC(STATE, CALL_INFO);                                                                                     \
        (STATE)->stackTop.valuePointer = (CALL_INFO)->functionTop.valuePointer;                                        \
        EXP;                                                                                                           \
        if ((STATE)->callInfoList != (CALL_INFO)) {                                                                    \
            goto LZrExecutionDone;                                                                                     \
        }                                                                                                              \
        UPDATE_BASE(CALL_INFO);                                                                                        \
    } while (0)

#define RELOAD_DESTINATION_AFTER_PROTECT(CALL_INFO, INSTRUCTION)                                                       \
    do {                                                                                                               \
        UPDATE_BASE(CALL_INFO);                                                                                        \
        destination = E(INSTRUCTION) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(INSTRUCTION));       \
    } while (0)

#define ZrCore_Debug_RunError(STATE, ...)                                                                              \
    do {                                                                                                               \
        execution_admission_save_pc(&admission);                                                                       \
        if (execution_raise_vm_runtime_error((STATE), &callInfo, __VA_ARGS__)) {                                      \
            goto LZrReturning;                                                                                         \
        }                                                                                                              \
    } while (0)

/* No frame was entered. When the stack is full, the error is already pending. */
#define KNOWN_VM_CALL_FAILED(MESSAGE) do { \
    if (state->hasCurrentException) { \
        if (execution_unwind_exception_to_handler(state, &callInfo)) goto LZrReturning; \
        ZrCore_Exception_Throw(state, state->currentExceptionStatus); \
    } \
    ZrCore_Debug_RunError(state, MESSAGE); \
} while (0)

/* Keep a script exception raised by the overload. Only a failed dispatch with
 * no pending exception becomes TypeError. */
#define OPERATOR_FAILED(OP) do { \
    SAVE_STATE(state, callInfo); \
    execution_clear_pending_control(state); \
    if (!state->hasCurrentException && \
        !ZrCore_Exception_RaiseNamedRuntimeError(state, "TypeError", "unsupported operator " OP, callInfo)) { \
        ZrCore_Debug_RunError(state, "unsupported operator " OP); \
    } \
    if (execution_unwind_exception_to_handler(state, &callInfo)) goto LZrReturning; \
    ZrCore_Exception_Throw(state, state->currentExceptionStatus); \
} while (0)

#define REQUIRE_DYNAMIC_CALLABLE(VALUE)                                                                               \
    do {                                                                                                              \
        SZrTypeValue *dynCallErrorValue__ = (VALUE);                                                                    \
        if (execution_dynamic_call_is_noncallable(state, dynCallErrorValue__)) {                                       \
            ZrCore_Debug_RunError(state, "Attempted to call non-callable value (type=%d)",                           \
                    dynCallErrorValue__ != ZR_NULL ? (int)dynCallErrorValue__->type : -1);                              \
        }                                                                                                             \
    } while (0)

#define RESUME_AFTER_NATIVE_CALL(STATE, CALL_INFO)                                                                     \
    do {                                                                                                               \
        execution_admission_refresh(&admission, (STATE));                                                             \
        admission.resourceRemaining = 0u;                                                                            \
        if (ZR_UNLIKELY((STATE)->executionBudget != ZR_NULL) &&                                                       \
            !ZrCore_ExecutionBudget_Poll((STATE), ZR_FALSE)) {                                                         \
            ZrCore_ExecutionBudget_UnwindVmFrames(STATE);                                                              \
            goto LZrExecutionDone;                                                                                     \
        }                                                                                                              \
        if ((STATE)->hasCurrentException) {                                                                           \
            if (execution_unwind_exception_to_handler((STATE), &(CALL_INFO))) {                                       \
                goto LZrReturning;                                                                                    \
            }                                                                                                         \
            /* No script handler: the VM frame was unwound. Deliver the original error to the host. */                \
            ZrCore_Exception_Throw((STATE), (STATE)->currentExceptionStatus);                                         \
        }                                                                                                             \
        if ((CALL_INFO) != ZR_NULL &&                                                                                  \
            (((STATE)->stackTop.valuePointer < (CALL_INFO)->functionBase.valuePointer + 1) ||                         \
             ((STATE)->stackTop.valuePointer > (CALL_INFO)->functionTop.valuePointer))) {                             \
            (STATE)->stackTop.valuePointer = (CALL_INFO)->functionTop.valuePointer;                                    \
        }                                                                                                              \
        UPDATE_BASE(CALL_INFO);                                                                                        \
        UPDATE_TRAP(CALL_INFO);                                                                                        \
        EXECUTION_POLL_AFTER_ALLOCATION();                                                                            \
    } while (0)

#define JUMP(CALL_INFO, INSTRUCTION, OFFSET)                                                                           \
    {                                                                                                                  \
        programCounter += A2(INSTRUCTION) + (OFFSET);                                                                  \
        UPDATE_TRAP(CALL_INFO);                                                                                        \
    }
#define JUMP_FAST(CALL_INFO, INSTRUCTION, OFFSET)                                                                      \
    {                                                                                                                  \
        programCounter += A2(INSTRUCTION) + (OFFSET);                                                                  \
        UPDATE_TRAP_FAST(CALL_INFO);                                                                                   \
    }
#define JUMP1_16(CALL_INFO, INSTRUCTION, OFFSET)                                                                       \
    {                                                                                                                  \
        programCounter += (TZrInt16)B1(INSTRUCTION) + (OFFSET);                                                        \
        UPDATE_TRAP(CALL_INFO);                                                                                        \
    }
#define JUMP1_16_FAST(CALL_INFO, INSTRUCTION, OFFSET)                                                                  \
    {                                                                                                                  \
        programCounter += (TZrInt16)B1(INSTRUCTION) + (OFFSET);                                                        \
        UPDATE_TRAP_FAST(CALL_INFO);                                                                                   \
    }

LZrStart:
#ifdef ZR_VM_HOST_JIT_DISPATCH
    enteringMethod = ZR_TRUE;
#endif
    trap = state->debugHookSignal;
    profileRuntime = (state != ZR_NULL && state->global != ZR_NULL) ? state->global->profileRuntime : ZR_NULL;
    recordInstructions = (profileRuntime != ZR_NULL && profileRuntime->recordInstructions) ? ZR_TRUE : ZR_FALSE;
    recordHelpers = (profileRuntime != ZR_NULL && profileRuntime->recordHelpers) ? ZR_TRUE : ZR_FALSE;
    UPDATE_FAST_DISPATCH_MODE();
LZrReturning: {
        execution_admission_refresh(&admission, state);
        SZrTypeValue *functionBaseValue = ZrCore_Stack_GetValueNoProfile(callInfo->functionBase.valuePointer);
        SZrFunction *function = callInfo->metadataFunction;
        frameCallableObject = functionBaseValue->value.object;
        if (function == ZR_NULL) {
            function = execution_try_resolve_vm_metadata_function_fast(
                    state, functionBaseValue, &frameCallableObject);
            callInfo->metadataFunction = function;
        }

        frameFunctionBase = callInfo->functionBase.valuePointer;
        if (function == ZR_NULL || frameCallableObject == ZR_NULL) {
            ZrCore_Debug_RunError(state, "invalid VM frame callable metadata");
        }
        frameFunction = function;
        closure = (functionBaseValue != ZR_NULL &&
                   functionBaseValue->type == ZR_VALUE_TYPE_CLOSURE &&
                   !functionBaseValue->isNative)
                          ? ZR_CAST_VM_CLOSURE(state, functionBaseValue->value.object)
                          : ZR_NULL;
        if (ZR_UNLIKELY(!function->instructionsVerified)) {
            function->instructionsVerified = ZrCore_Function_VerifyInstructions(function);
            if (!function->instructionsVerified && !function_verify_guarded_instructions(function))
                ZrCore_Debug_RunError(state, "invalid VM bytecode body");
        }
        verifiedFastBody = (function->instructionsVerified && function->instructionsList[function->instructionsLength - 1u].instruction.operationCode ==
                            ZR_INSTRUCTION_ENUM(FUNCTION_RETURN));
        constants = function->constantValueList;
        instructionsEnd = function->instructionsList + function->instructionsLength;
        instructionsEndFast1 = instructionsEnd - 1;
        programCounter = callInfo->context.context.programCounter - 1;
        base = callInfo->functionBase.valuePointer + 1;
        profilePreviousProgramCounter = ZR_NULL;
        profilePreviousFrameFunction = ZR_NULL;
        UPDATE_FAST_DISPATCH_MODE();
}
#ifdef ZR_VM_HOST_JIT_DISPATCH
    if (state->global->jitDispatch && trap == ZR_DEBUG_SIGNAL_NONE && frameFunction->instructionsLength) {
        jitPc = (TZrUInt32)(programCounter + 1 - frameFunction->instructionsList);
        if (enteringMethod && !jitPc) {
            jitKind = ZR_JIT_METHOD;
            jitRegion = frameFunction->instructionsList[0].instruction.operationCode == ZR_INSTRUCTION_ENUM(GET_MEMBER_SLOT);
            goto LZrTryNative;
        }
        if (jitHasLoops && jitPc && jitPc < frameFunction->instructionsLength && execution_jit_known_call(*programCounter)) {
            for (unsigned j = 0; j < 16; ++j) {
                if (jitLoops[j].words == frameFunction->instructionsList && jitLoops[j].count >= 256 && jitLoops[j].header < jitPc) {
                    jitRegion = jitLoops[j].header + 1;
                    jitKind = ZR_JIT_CALL_RESUME;
                    goto LZrTryNative;
                }
            }
        }
    }
    goto LZrAfterNative;
LZrJitBackedge: {
        jitPc = (TZrUInt32)(programCounter + 1 - frameFunction->instructionsList);
        SZrJitLoopCounter *loop = &jitLoops[(((uintptr_t)frameFunction->instructionsList >> 4) ^ jitPc) & 15];
        if (loop->words != frameFunction->instructionsList || loop->header != jitPc) {
            loop->words = frameFunction->instructionsList;
            loop->header = jitPc;
            loop->count = 0;
        }
        if (++loop->count < 256 || (loop->count & 31)) goto LZrAfterNative;
        jitHasLoops = ZR_TRUE;
        jitRegion = jitPc + 1;
        jitKind = ZR_JIT_LOOP;
        execution_admission_refresh(&admission, state);
    }
LZrTryNative: {
        SZrJitExitState exitState = {0};
        enteringMethod = ZR_FALSE;
        if (execution_try_jit(state, frameFunction, base, admission.mutatorRemaining, jitPc, jitRegion, jitKind, &exitState)) {
            admission.mutatorRemaining -= exitState.executed;
            programCounter = frameFunction->instructionsList + exitState.resumePc - 1;
            if (exitState.kind == ZR_JIT_SAFEPOINT && !admission.mutatorRemaining) {
                callInfo->context.context.programCounter = programCounter + 1;
                state->previousProgramCounter = exitState.resumePc;
                state->stackTop.valuePointer = callInfo->functionTop.valuePointer;
                admission.mutatorRemaining = ZR_EXECUTION_SAFEPOINT_POLL_INSTRUCTION_BUDGET;
                executionBoundaryStatus = execution_poll_with_result_root(&executionContext, state, programCounter + 1, &ret);
                if (executionBoundaryStatus == ZR_EXECUTION_BOUNDARY_RELOADED) {
                    callInfo = executionContext.callInfo;
                    goto LZrReturning;
                }
                if (executionBoundaryStatus != ZR_EXECUTION_BOUNDARY_OK)
                    ZrCore_Debug_RunError(state, "execution safepoint poll failed: %s", ZrCore_Execution_BoundaryStatusName(executionBoundaryStatus));
                if (!state->global->jitDispatch || state->debugHookSignal || state->executionBudget ||
                    callInfo != state->callInfoList || callInfo->metadataFunction != frameFunction) {
                    callInfo = state->callInfoList;
                    goto LZrReturning;
                }
                base = callInfo->functionBase.valuePointer + 1;
                jitPc = exitState.resumePc;
                jitKind = ZR_JIT_POLL_RESUME;
                goto LZrTryNative;
            }
        } else if (state->global->jitSkip) state->global->jitSkip(state->global->jitRuntime);
    }
LZrAfterNative:
    enteringMethod = ZR_FALSE;
#endif
    if (ZR_UNLIKELY(trap != ZR_DEBUG_SIGNAL_NONE)) {
        // todo
    }
    for (;;) {
        TZrStackValuePointer currentFunctionBase = ZR_NULL;
        SZrTypeValue *currentFunctionBaseValue = ZR_NULL;
        SZrRawObject *currentCallableObject = ZR_NULL;
        SZrFunction *currentFunction = frameFunction;
        TZrStackValuePointer packedDirectValueBase = ZR_NULL;

        TZrInstruction instruction;
        SZrTypeValue *destination = &ret;
        /*
         * fetch instruction
         */
        if (callInfo != ZR_NULL && callInfo->functionBase.valuePointer != ZR_NULL) {
            currentFunctionBase = callInfo->functionBase.valuePointer;
            currentFunctionBaseValue = ZrCore_Stack_GetValueNoProfile(currentFunctionBase);
            if (currentFunctionBaseValue != ZR_NULL) {
                currentCallableObject = currentFunctionBaseValue->value.object;
            }
            if (currentFunctionBase != frameFunctionBase || currentCallableObject != frameCallableObject) {
                currentFunction = execution_try_resolve_vm_metadata_function_fast(state,
                                                                                 currentFunctionBaseValue,
                                                                                 &currentCallableObject);
                if (currentFunction == ZR_NULL || currentCallableObject == ZR_NULL) {
                    ZrCore_Debug_RunError(state, "invalid VM frame callable metadata");
                    break;
                }
                frameFunctionBase = currentFunctionBase;
                frameCallableObject = currentCallableObject;
                frameFunction = currentFunction;
                closure = (currentFunctionBaseValue->type == ZR_VALUE_TYPE_CLOSURE &&
                           !currentFunctionBaseValue->isNative)
                                  ? ZR_CAST_VM_CLOSURE(state, currentCallableObject)
                                  : ZR_NULL;
                if (ZR_UNLIKELY(!currentFunction->instructionsVerified)) {
                    currentFunction->instructionsVerified = ZrCore_Function_VerifyInstructions(currentFunction);
                    if (!currentFunction->instructionsVerified && !function_verify_guarded_instructions(currentFunction))
                        ZrCore_Debug_RunError(state, "invalid VM bytecode body");
                }
                verifiedFastBody = (currentFunction->instructionsVerified && currentFunction->instructionsList[currentFunction->instructionsLength - 1u].instruction.operationCode ==
                                    ZR_INSTRUCTION_ENUM(FUNCTION_RETURN));
                constants = currentFunction->constantValueList;
                instructionsEnd = currentFunction->instructionsList + currentFunction->instructionsLength;
                instructionsEndFast1 = instructionsEnd - 1;
                /* Synchronous calls can move the stack while SAVE_PC still names
                 * the current instruction. Preserve our progress when refreshing
                 * a relocated frame; actual frame transitions use LZrReturning. */
                base = currentFunctionBase + 1;
                profilePreviousProgramCounter = ZR_NULL;
                profilePreviousFrameFunction = ZR_NULL;
            }
        }
        packedDirectValueBase =
                execution_packed_direct_value_frame_base(currentFunction, base);
        FETCH_PREPARE_OR_BREAK(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
        if (ZR_FALSE) {
LZrSlowFetch:
            FETCH_PREPARE_OR_GOTO_DONE(slowFetchAdvance);
            ZR_INSTRUCTION_DISPATCH(instruction)
        }
        if (ZR_LIKELY(fastDispatchMode)) {
            ZR_FAST_INSTRUCTION_DISPATCH(instruction)
        }
LZrFastInstruction_FALLBACK:
        PREPARE_SHARED_DESTINATION();
#endif
        ZR_INSTRUCTION_DISPATCH(instruction) {
            ZR_INSTRUCTION_LABEL(NOP) {
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_GET_STACK: {
                EXECUTE_GET_STACK_BODY_FAST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(GET_STACK) {
                EXECUTE_GET_STACK_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SET_STACK: {
                EXECUTE_SET_STACK_BODY_FAST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SET_STACK) {
                EXECUTE_SET_STACK_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_GET_CONSTANT: {
                EXECUTE_GET_CONSTANT_BODY_FAST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(GET_CONSTANT) {
                EXECUTE_GET_CONSTANT_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_RESET_STACK_NULL: {
                EXECUTE_RESET_STACK_NULL_BODY();
            }
            DONE_FAST(1);
#endif
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_RESET_STACK_NULL2: {
                EXECUTE_RESET_STACK_NULL2_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(RESET_STACK_NULL) {
                EXECUTE_RESET_STACK_NULL_BODY();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(RESET_STACK_NULL2) {
                EXECUTE_RESET_STACK_NULL2_BODY();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SET_CONSTANT) {
                // ZR_ASSERT(ZR_VALUE_IS_TYPE_UNSIGNED_INT(A2(instruction)));
                //*CONST(ret.value.nativeObject.nativeUInt64) = BASE(B1(instruction))->value;
                *CONST(A2(instruction)) = *destination;
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_GET_CLOSURE:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(GET_CLOSURE) {
                // ZR_ASSERT(ZR_VALUE_IS_TYPE_UNSIGNED_INT(A2(instruction)));
                // closure function to access
                ZrCore_Value_Copy(state, destination, ZrCore_ClosureValue_GetValue(CLOSURE(A2(instruction))));
                // BASE(B1(instruction))->value = CLOSURE(ret.value.nativeObject.nativeUInt64);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SET_CLOSURE:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(SET_CLOSURE) {
                // ZR_ASSERT(ZR_VALUE_IS_TYPE_UNSIGNED_INT(A2(instruction)));
                SZrClosureValue *closureValue = CLOSURE(A2(instruction));
                SZrTypeValue *value = ZrCore_ClosureValue_GetValue(closureValue);
                SZrTypeValue *newValue = destination;
                // closure function to access
                ZrCore_Value_Copy(state, value, newValue);
                // CLOSURE(ret.value.nativeObject.nativeUInt64) = BASE(B1(instruction))->value;
                ZrCore_Value_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(closureValue), newValue);
                // *CLOSURE(ret.value.nativeObject.nativeUInt64) = BASE(B1(instruction))->value;
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(ASYNC_START) {
                SZrTypeValue output;
                ZrCore_Value_ResetAsNull(&output);
                callInfo->context.context.programCounter = programCounter;
                if (!state->global->startSourceTask ||
                    !state->global->startSourceTask(state, FRAME_VALUE_SLOT(A1(instruction)), &output)) {
                    ZrCore_Debug_RunError(state, "Could not start async task");
                }
                UPDATE_BASE(callInfo);
                PREPARE_SHARED_DESTINATION();
                ZrCore_Value_AssignMaterializedStackValue(state, destination, &output);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(AWAIT_TASK) {
                SZrTypeValue output;
                TZrBool pending = ZR_FALSE;
                ZrCore_Value_ResetAsNull(&output);
                callInfo->context.context.programCounter = programCounter;
                if (state->sourceTaskFrame != callInfo || !state->global->pollSourceTask ||
                    !state->global->pollSourceTask(state, FRAME_VALUE_SLOT(A1(instruction)), &output, &pending)) {
                    if (state->hasCurrentException) {
                        execution_clear_pending_control(state);
                        if (execution_unwind_exception_to_handler(state, &callInfo)) goto LZrReturning;
                        ZrCore_Exception_Throw(state, state->currentExceptionStatus);
                    }
                    ZrCore_Debug_RunError(state, "Invalid async suspension point");
                }
                if (pending) {
                    ZrCore_Value_AssignMaterializedStackValue(state, &(state->stackBase.valuePointer + 1)->value, &ret);
                    state->sourceTaskPending = ZR_TRUE;
                    goto LZrExecutionDone;
                }
                UPDATE_BASE(callInfo);
                PREPARE_SHARED_DESTINATION();
                ZrCore_Value_AssignMaterializedStackValue(state, destination, &output);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(TO_BOOL) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (ZR_VALUE_IS_TYPE_NULL(opA->type)) {
                    ZR_VALUE_FAST_SET(destination, nativeBool, ZR_FALSE, ZR_VALUE_TYPE_BOOL);
                } else if (ZR_VALUE_IS_TYPE_BOOL(opA->type)) {
                    *destination = *opA;
                } else if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type)) {
                    ZR_VALUE_FAST_SET(destination,
                                      nativeBool,
                                      opA->value.nativeObject.nativeInt64 != 0,
                                      ZR_VALUE_TYPE_BOOL);
                } else if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type)) {
                    ZR_VALUE_FAST_SET(destination,
                                      nativeBool,
                                      opA->value.nativeObject.nativeUInt64 != 0,
                                      ZR_VALUE_TYPE_BOOL);
                } else if (ZR_VALUE_IS_TYPE_FLOAT(opA->type)) {
                    ZR_VALUE_FAST_SET(destination,
                                      nativeBool,
                                      opA->value.nativeObject.nativeDouble != 0.0,
                                      ZR_VALUE_TYPE_BOOL);
                } else {
                    SZrMeta *meta = ZrCore_Value_GetMeta(state, opA, ZR_META_TO_BOOL);
                    if (meta != ZR_NULL && meta->function != ZR_NULL) {
                        // 调用元方法
                        TZrStackValuePointer savedStackTop = state->stackTop.valuePointer;
                        SZrCallInfo *savedCallInfo = state->callInfoList;
                        PROTECT_E(state, callInfo, {
                            TZrStackValuePointer metaBase = ZR_NULL;
                            TZrStackValuePointer restoredStackTop = savedStackTop;
                            TZrBool metaCallSucceeded = execution_invoke_meta_call(state,
                                                                                  savedCallInfo,
                                                                                  savedStackTop,
                                                                                  callInfo->functionTop.valuePointer,
                                                                                  meta,
                                                                                  opA,
                                                                                  ZR_NULL,
                                                                                  ZR_META_CALL_UNARY_ARGUMENT_COUNT,
                                                                                  &metaBase,
                                                                                  &restoredStackTop);
                            RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                            if (metaCallSucceeded) {
                                SZrTypeValue *returnValue = ZrCore_Stack_GetValue(metaBase);
                                if (returnValue->type == ZR_VALUE_TYPE_BOOL) {
                                    ZrCore_Value_Copy(state, destination, returnValue);
                                } else {
                                    // 元方法返回类型错误，使用默认转换
                                    ZR_VALUE_FAST_SET(destination, nativeBool, ZR_TRUE, ZR_VALUE_TYPE_BOOL);
                                }
                            } else {
                                // 调用失败，使用默认转换
                                ZR_VALUE_FAST_SET(destination, nativeBool, ZR_TRUE, ZR_VALUE_TYPE_BOOL);
                            }
                            state->stackTop.valuePointer = restoredStackTop;
                            state->callInfoList = savedCallInfo;
                        });
                    } else {
                        // 无元方法，使用内置转换逻辑
                        if (ZR_VALUE_IS_TYPE_STRING(opA->type)) {
                            SZrString *str = ZR_CAST_STRING(state, opA->value.object);
                            TZrSize len = (str->shortStringLength < ZR_VM_LONG_STRING_FLAG) ? str->shortStringLength : str->longStringLength;
                            ZR_VALUE_FAST_SET(destination, nativeBool, len > 0, ZR_VALUE_TYPE_BOOL);
                        } else {
                            // 对象类型，默认返回 true
                            ZR_VALUE_FAST_SET(destination, nativeBool, ZR_TRUE, ZR_VALUE_TYPE_BOOL);
                        }
                    }
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(TO_INT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type)) {
                    *destination = *opA;
                } else if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type)) {
                    ZrCore_Value_InitAsInt(state, destination, (TZrInt64)opA->value.nativeObject.nativeUInt64);
                } else {
                    SZrMeta *meta = ZrCore_Value_GetMeta(state, opA, ZR_META_TO_INT);
                    TZrInt64 builtinResult;
                    if (destination->ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE &&
                        meta_try_builtin_number_to_int(state, meta, opA, &builtinResult)) {
                    ZrCore_Value_InitAsInt(state, destination, builtinResult);
                    } else if (meta != ZR_NULL && meta->function != ZR_NULL) {
                    // 调用元方法
                    TZrStackValuePointer savedStackTop = state->stackTop.valuePointer;
                    SZrCallInfo *savedCallInfo = state->callInfoList;
                    PROTECT_E(state, callInfo, {
                        TZrStackValuePointer metaBase = ZR_NULL;
                        TZrStackValuePointer restoredStackTop = savedStackTop;
                        TZrBool metaCallSucceeded = execution_invoke_meta_call(state,
                                                                              savedCallInfo,
                                                                              savedStackTop,
                                                                              callInfo->functionTop.valuePointer,
                                                                              meta,
                                                                              opA,
                                                                              ZR_NULL,
                                                                              ZR_META_CALL_UNARY_ARGUMENT_COUNT,
                                                                              &metaBase,
                                                                              &restoredStackTop);
                        RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                        if (metaCallSucceeded) {
                            SZrTypeValue *returnValue = ZrCore_Stack_GetValue(metaBase);
                            if (ZR_VALUE_IS_TYPE_INT(returnValue->type)) {
                                ZrCore_Value_Copy(state, destination, returnValue);
                            } else {
                                // 元方法返回类型错误，使用默认转换
                                ZrCore_Value_InitAsInt(state, destination, 0);
                            }
                        } else {
                            // 调用失败，使用默认转换
                            ZrCore_Value_InitAsInt(state, destination, 0);
                        }
                        state->stackTop.valuePointer = restoredStackTop;
                        state->callInfoList = savedCallInfo;
                    });
                    } else {
                    // 无元方法，使用内置转换逻辑
                    if (ZR_VALUE_IS_TYPE_FLOAT(opA->type)) {
                        ZrCore_Value_InitAsInt(state, destination, (TZrInt64) opA->value.nativeObject.nativeDouble);
                    } else if (ZR_VALUE_IS_TYPE_BOOL(opA->type)) {
                        ZrCore_Value_InitAsInt(state, destination, opA->value.nativeObject.nativeBool ? ZR_TRUE : ZR_FALSE);
                    } else {
                        // 其他类型无法转换，返回 0
                        ZrCore_Value_InitAsInt(state, destination, 0);
                    }
                    }
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(TO_UINT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type)) {
                    *destination = *opA;
                } else if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type)) {
                    ZrCore_Value_InitAsUInt(state, destination, (TZrUInt64)opA->value.nativeObject.nativeInt64);
                } else {
                    SZrMeta *meta = ZrCore_Value_GetMeta(state, opA, ZR_META_TO_UINT);
                    if (meta != ZR_NULL && meta->function != ZR_NULL) {
                    // 调用元方法
                    TZrStackValuePointer savedStackTop = state->stackTop.valuePointer;
                    SZrCallInfo *savedCallInfo = state->callInfoList;
                    PROTECT_E(state, callInfo, {
                        TZrStackValuePointer metaBase = ZR_NULL;
                        TZrStackValuePointer restoredStackTop = savedStackTop;
                        TZrBool metaCallSucceeded = execution_invoke_meta_call(state,
                                                                              savedCallInfo,
                                                                              savedStackTop,
                                                                              callInfo->functionTop.valuePointer,
                                                                              meta,
                                                                              opA,
                                                                              ZR_NULL,
                                                                              ZR_META_CALL_UNARY_ARGUMENT_COUNT,
                                                                              &metaBase,
                                                                              &restoredStackTop);
                        RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                        if (metaCallSucceeded) {
                            SZrTypeValue *returnValue = ZrCore_Stack_GetValue(metaBase);
                            if (ZR_VALUE_IS_TYPE_INT(returnValue->type)) {
                                ZrCore_Value_Copy(state, destination, returnValue);
                            } else {
                                // 元方法返回类型错误，使用默认转换
                                ZrCore_Value_InitAsUInt(state, destination, 0);
                            }
                        } else {
                            // 调用失败，使用默认转换
                            ZrCore_Value_InitAsUInt(state, destination, 0);
                        }
                        state->stackTop.valuePointer = restoredStackTop;
                        state->callInfoList = savedCallInfo;
                    });
                    } else {
                    // 无元方法，使用内置转换逻辑
                    if (ZR_VALUE_IS_TYPE_FLOAT(opA->type)) {
                        ZrCore_Value_InitAsUInt(state, destination, (TZrUInt64) opA->value.nativeObject.nativeDouble);
                    } else if (ZR_VALUE_IS_TYPE_BOOL(opA->type)) {
                        ZrCore_Value_InitAsUInt(state, destination, opA->value.nativeObject.nativeBool ? ZR_TRUE : ZR_FALSE);
                    } else {
                        // 其他类型无法转换，返回 0
                        ZrCore_Value_InitAsUInt(state, destination, 0);
                    }
                    }
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(TO_FLOAT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (ZR_VALUE_IS_TYPE_FLOAT(opA->type)) {
                    *destination = *opA;
                } else if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type)) {
                    ZrCore_Value_InitAsFloat(state, destination, (TZrFloat64)opA->value.nativeObject.nativeInt64);
                } else if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type)) {
                    ZrCore_Value_InitAsFloat(state, destination, (TZrFloat64)opA->value.nativeObject.nativeUInt64);
                } else {
                    SZrMeta *meta = ZrCore_Value_GetMeta(state, opA, ZR_META_TO_FLOAT);
                    if (meta != ZR_NULL && meta->function != ZR_NULL) {
                    // 调用元方法
                    TZrStackValuePointer savedStackTop = state->stackTop.valuePointer;
                    SZrCallInfo *savedCallInfo = state->callInfoList;
                    PROTECT_E(state, callInfo, {
                        TZrStackValuePointer metaBase = ZR_NULL;
                        TZrStackValuePointer restoredStackTop = savedStackTop;
                        TZrBool metaCallSucceeded = execution_invoke_meta_call(state,
                                                                              savedCallInfo,
                                                                              savedStackTop,
                                                                              callInfo->functionTop.valuePointer,
                                                                              meta,
                                                                              opA,
                                                                              ZR_NULL,
                                                                              ZR_META_CALL_UNARY_ARGUMENT_COUNT,
                                                                              &metaBase,
                                                                              &restoredStackTop);
                        RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                        if (metaCallSucceeded) {
                            SZrTypeValue *returnValue = ZrCore_Stack_GetValue(metaBase);
                            if (ZR_VALUE_IS_TYPE_FLOAT(returnValue->type)) {
                                ZrCore_Value_Copy(state, destination, returnValue);
                            } else {
                                // 元方法返回类型错误，使用默认转换
                                ZrCore_Value_InitAsFloat(state, destination, 0.0);
                            }
                        } else {
                            // 调用失败，使用默认转换
                            ZrCore_Value_InitAsFloat(state, destination, 0.0);
                        }
                        state->stackTop.valuePointer = restoredStackTop;
                        state->callInfoList = savedCallInfo;
                    });
                    } else {
                    // 无元方法，使用内置转换逻辑
                    if (ZR_VALUE_IS_TYPE_BOOL(opA->type)) {
                        ZrCore_Value_InitAsFloat(state, destination, opA->value.nativeObject.nativeBool ? (TZrFloat64)ZR_TRUE : (TZrFloat64)ZR_FALSE);
                    } else {
                        // 其他类型无法转换，返回 0.0
                        ZrCore_Value_InitAsFloat(state, destination, 0.0);
                    }
                    }
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_TO_FLOAT_SIGNED: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_TYPED_TO_FLOAT_SIGNED_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(TO_FLOAT_SIGNED) {
                EXECUTE_TYPED_TO_FLOAT_SIGNED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_TO_FLOAT_UNSIGNED: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_TO_FLOAT_UNSIGNED_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(TO_FLOAT_UNSIGNED) {
                EXECUTE_TYPED_TO_FLOAT_UNSIGNED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_TO_INT_FLOAT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_TO_INT_FLOAT_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(TO_INT_FLOAT) {
                EXECUTE_TYPED_TO_INT_FLOAT_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_TO_INT_UNSIGNED: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_TO_INT_UNSIGNED_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(TO_INT_UNSIGNED) {
                EXECUTE_TYPED_TO_INT_UNSIGNED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_TO_UINT_FLOAT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_TO_UINT_FLOAT_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(TO_UINT_FLOAT) {
                EXECUTE_TYPED_TO_UINT_FLOAT_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_TO_UINT_SIGNED: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_TYPED_TO_UINT_SIGNED_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(TO_UINT_SIGNED) {
                EXECUTE_TYPED_TO_UINT_SIGNED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_TO_STRING:
#endif
            ZR_INSTRUCTION_LABEL(TO_STRING) {
                SZrString *resultString;

                opA = FRAME_VALUE_SLOT(A1(instruction));
                resultString = ZrCore_Value_ConvertToString(state, opA);
                UPDATE_BASE(callInfo);
                destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));
                if (resultString != ZR_NULL) {
                    ZrCore_Value_InitAsRawObject(state, destination, ZR_CAST_RAW_OBJECT_AS_SUPER(resultString));
                    destination->type = ZR_VALUE_TYPE_STRING;
                } else {
                    // 转换失败，返回 null
                    ZrCore_Value_ResetAsNull(destination);
                }
                EXECUTION_POLL_AFTER_ALLOCATION();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(TO_STRUCT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                // operand1[1] 存储类型名称常量索引
                TZrUInt16 typeNameConstantIndex = B1(instruction);
                destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));
                if (currentFunction != ZR_NULL && typeNameConstantIndex < currentFunction->constantValueLength) {
                    SZrTypeValue *typeNameValue = CONST(typeNameConstantIndex);
                    if (typeNameValue->type == ZR_VALUE_TYPE_STRING) {
                        SZrString *typeName = ZR_CAST_STRING(state, typeNameValue->value.object);
                        
                        // 1. 优先尝试通过元方法进行转换
                        // 如果定义了 ZR_META_TO_STRUCT，使用它；否则直接查找原型
                        // 注意：ZR_META_TO_STRUCT 可能不在标准元方法列表中，需要检查是否支持
                        // 如果opA是对象类型，尝试从对象的prototype中查找元方法
                        SZrMeta *meta = ZR_NULL;
                        if (opA->type == ZR_VALUE_TYPE_OBJECT) {
                            SZrObject *obj = ZR_CAST_OBJECT(state, opA->value.object);
                            if (obj != ZR_NULL && obj->prototype != ZR_NULL) {
                                // 尝试查找TO_STRUCT元方法（如果存在）
                                // 注意：ZR_META_TO_STRUCT可能不在标准枚举中，这里先查找原型链
                                // 如果未来添加了ZR_META_TO_STRUCT，可以在这里使用
                                // TODO: 目前暂时跳过元方法查找，直接查找原型
                            }
                        }
                        if (meta != ZR_NULL && meta->function != ZR_NULL) {
                            // 调用元方法
                            TZrStackValuePointer savedStackTop = state->stackTop.valuePointer;
                            SZrCallInfo *savedCallInfo = state->callInfoList;
                            PROTECT_E(state, callInfo, {
                                TZrStackValuePointer metaBase = ZR_NULL;
                                TZrStackValuePointer restoredStackTop = savedStackTop;
                                TZrBool metaCallSucceeded = execution_invoke_meta_call(state,
                                                                                      savedCallInfo,
                                                                                      savedStackTop,
                                                                                      savedStackTop,
                                                                                      meta,
                                                                                      opA,
                                                                                      typeNameValue,
                                                                                      ZR_META_CALL_MAX_ARGUMENTS,
                                                                                      &metaBase,
                                                                                      &restoredStackTop);
                                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                                if (metaCallSucceeded) {
                                    SZrTypeValue *returnValue = ZrCore_Stack_GetValue(metaBase);
                                    ZrCore_Value_Copy(state, destination, returnValue);
                                } else {
                                    ZrCore_Value_ResetAsNull(destination);
                                }
                                state->stackTop.valuePointer = restoredStackTop;
                                state->callInfoList = savedCallInfo;
                            });
                        } else {
                            // 2. 无元方法，尝试查找类型原型并执行转换
                            SZrObjectPrototype *prototype = find_type_prototype(state, typeName, ZR_OBJECT_PROTOTYPE_TYPE_STRUCT);
                            if (prototype != ZR_NULL) {
                                // 找到原型，执行转换
                                if (!convert_to_struct(state, opA, prototype, destination)) {
                                    ZrCore_Value_ResetAsNull(destination);
                                }
                            } else {
                                // 3. 找不到原型，如果源值是对象，尝试直接复制
                                // 这允许在运行时动态创建 struct（如果类型系统支持）
                                if (ZR_VALUE_IS_TYPE_OBJECT(opA->type)) {
                                    // TODO: 暂时直接复制对象（后续需要设置正确的原型）
                                    ZrCore_Value_Copy(state, destination, opA);
                                } else {
                                    ZrCore_Value_ResetAsNull(destination);
                                }
                            }
                        }
                    } else {
                        // 类型名称常量类型错误
                        ZrCore_Value_ResetAsNull(destination);
                    }
                } else {
                    // 常量索引越界
                    ZrCore_Value_ResetAsNull(destination);
                }
                if (E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG) {
                    (void)ZrCore_Function_CopyObjectValueToFrameSlotInline(state,
                                                                           currentFunction,
                                                                           base,
                                                                           E(instruction),
                                                                           destination);
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(TO_OBJECT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));
                if (currentFunction != ZR_NULL && B1(instruction) < currentFunction->constantValueLength) {
                    (void)ZrCore_Execution_ToObject(state, callInfo, destination, opA, CONST(B1(instruction)));
                } else {
                    ZrCore_Value_ResetAsNull(destination);
                }
                if (E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG) {
                    (void)ZrCore_Function_CopyObjectValueToFrameSlotInline(state,
                                                                           currentFunction,
                                                                           base,
                                                                           E(instruction),
                                                                           destination);
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD: {
                FAST_PREPARE_DESTINATION();
                goto LZrInstruction_ADD;
            }
#endif
            ZR_INSTRUCTION_LABEL(ADD) {
                SZrTypeValue builtinResult;
                TZrBool builtinNeedsTemporaryResult;

                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if ((ZR_VALUE_IS_TYPE_INT(opA->type) || ZR_VALUE_IS_TYPE_BOOL(opA->type)) &&
                    (ZR_VALUE_IS_TYPE_INT(opB->type) || ZR_VALUE_IS_TYPE_BOOL(opB->type)) &&
                    !(ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_UNSIGNED_INT(opB->type))) {
                    TZrInt64 sum;
                    CHECK_ADD(execution_integral_operand(opA), execution_integral_operand(opB), &sum);
                    ZrCore_Value_InitAsInt(state, destination, sum);
                } else if (execution_try_builtin_add_exact_numeric_fast(state, destination, opA, opB)) {
                    // 精确数值对直接命中内联 fast path。
                } else {
                    builtinNeedsTemporaryResult = execution_builtin_add_requires_temporary_result(opA, opB);
                    if (destination == &ret || !builtinNeedsTemporaryResult) {
                        if (try_builtin_add(state, destination, opA, opB)) {
                            // 基础数值和字符串拼接直接在运行时处理。
                        } else {
                            PROTECT_E(state, callInfo, {
                                TZrBool succeeded = execution_invoke_frame_operator(
                                        state, callInfo, currentFunction, base,
                                        A1(instruction), B1(instruction), ZR_META_CALL_MAX_ARGUMENTS,
                                        ZR_META_ADD, E(instruction), &ret);
                                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                                if (!succeeded) OPERATOR_FAILED("+");
                            });
                        }
                    } else {
                        ZrCore_Value_ResetAsNull(&builtinResult);
                        if (try_builtin_add(state, &builtinResult, opA, opB)) {
                            UPDATE_BASE(callInfo);
                            destination = FRAME_VALUE_SLOT(E(instruction));
                            ZrCore_Value_Copy(state, destination, &builtinResult);
                            // 基础数值和字符串拼接直接在运行时处理。
                        } else {
                            PROTECT_E(state, callInfo, {
                                TZrBool succeeded = execution_invoke_frame_operator(
                                        state, callInfo, currentFunction, base,
                                        A1(instruction), B1(instruction), ZR_META_CALL_MAX_ARGUMENTS,
                                        ZR_META_ADD, E(instruction), &ret);
                                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                                if (!succeeded) OPERATOR_FAILED("+");
                            });
                        }
                    }
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_INT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_ADD_INT_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_INT) {
                EXECUTE_ADD_INT_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_INT_PLAIN_DEST: {
                EXECUTE_ADD_INT_BODY_PLAIN_DEST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_INT_PLAIN_DEST) {
                EXECUTE_ADD_INT_BODY_PLAIN_DEST();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_INT_CONST: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_ADD_INT_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_INT_CONST) {
                EXECUTE_ADD_INT_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_INT_CONST_PLAIN_DEST: {
                EXECUTE_ADD_INT_CONST_BODY_PLAIN_DEST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_INT_CONST_PLAIN_DEST) {
                EXECUTE_ADD_INT_CONST_BODY_PLAIN_DEST();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_SIGNED: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_TYPED_SIGNED_BINARY_BODY(CHECK_ADD);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_SIGNED) {
                EXECUTE_TYPED_SIGNED_BINARY_BODY(CHECK_ADD);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_SIGNED_PLAIN_DEST: {
                EXECUTE_TYPED_SIGNED_BINARY_BODY_PLAIN_DEST(CHECK_ADD);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_SIGNED_PLAIN_DEST) {
                EXECUTE_TYPED_SIGNED_BINARY_BODY_PLAIN_DEST(CHECK_ADD);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_SIGNED_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY(CHECK_ADD);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_SIGNED_CONST) {
                EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY(CHECK_ADD);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_SIGNED_CONST_PLAIN_DEST: {
                EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY_PLAIN_DEST(CHECK_ADD);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_SIGNED_CONST_PLAIN_DEST) {
                EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY_PLAIN_DEST(CHECK_ADD);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_SIGNED_LOAD_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_ADD_SIGNED_LOAD_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_SIGNED_LOAD_CONST) {
                EXECUTE_ADD_SIGNED_LOAD_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_SIGNED_LOAD_STACK_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_ADD_SIGNED_LOAD_STACK_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_SIGNED_LOAD_STACK_CONST) {
                EXECUTE_ADD_SIGNED_LOAD_STACK_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_SIGNED_LOAD_STACK: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_ADD_SIGNED_LOAD_STACK_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_SIGNED_LOAD_STACK) {
                EXECUTE_ADD_SIGNED_LOAD_STACK_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_SIGNED_MOD_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_ADD_SIGNED_MOD_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_SIGNED_MOD_CONST) {
                EXECUTE_ADD_SIGNED_MOD_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_SIGNED_LOAD_STACK_LOAD_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_ADD_SIGNED_LOAD_STACK_LOAD_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_SIGNED_LOAD_STACK_LOAD_CONST) {
                EXECUTE_ADD_SIGNED_LOAD_STACK_LOAD_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_UNSIGNED: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_UNSIGNED_BINARY_BODY(+);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_UNSIGNED) {
                EXECUTE_TYPED_UNSIGNED_BINARY_BODY(+);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_UNSIGNED_PLAIN_DEST: {
                EXECUTE_TYPED_UNSIGNED_BINARY_BODY_PLAIN_DEST(+);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_UNSIGNED_PLAIN_DEST) {
                EXECUTE_TYPED_UNSIGNED_BINARY_BODY_PLAIN_DEST(+);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_UNSIGNED_CONST: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY(+);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_UNSIGNED_CONST) {
                EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY(+);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_UNSIGNED_CONST_PLAIN_DEST: {
                EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY_PLAIN_DEST(+);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ADD_UNSIGNED_CONST_PLAIN_DEST) {
                EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY_PLAIN_DEST(+);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_FLOAT:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(ADD_FLOAT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_LIKELY(ZR_VALUE_IS_TYPE_FLOAT(opA->type) && ZR_VALUE_IS_TYPE_FLOAT(opB->type))) {
                    TZrFloat64 result = opA->value.nativeObject.nativeDouble + opB->value.nativeObject.nativeDouble;
                    ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, destination);
                    ZR_VALUE_FAST_SET(destination, nativeDouble, result, ZR_VALUE_TYPE_DOUBLE);
                } else {
                    SAVE_STATE(state, callInfo);
                    execution_apply_binary_numeric_float_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_ADD, destination, opA, opB, "ADD_FLOAT");
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_FLOAT_CONST:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(ADD_FLOAT_CONST) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = CONST(B1(instruction));
                if (ZR_LIKELY(ZR_VALUE_IS_TYPE_FLOAT(opA->type) && ZR_VALUE_IS_TYPE_FLOAT(opB->type))) {
                    TZrFloat64 result = opA->value.nativeObject.nativeDouble + opB->value.nativeObject.nativeDouble;
                    ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, destination);
                    ZR_VALUE_FAST_SET(destination, nativeDouble, result, ZR_VALUE_TYPE_DOUBLE);
                } else {
                    SAVE_STATE(state, callInfo);
                    execution_apply_binary_numeric_float_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_ADD, destination, opA, opB, "ADD_FLOAT_CONST");
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ADD_STRING:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(ADD_STRING) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_STRING(opA->type) && ZR_VALUE_IS_TYPE_STRING(opB->type));
                if (!execution_try_concat_exact_strings(state, destination, opA, opB)) {
                    UPDATE_BASE(callInfo);
                    destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));
                    ZrCore_Value_ResetAsNull(destination);
                }
                EXECUTION_POLL_AFTER_ALLOCATION();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SUB) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type)) {
                    TZrInt64 difference;
                    CHECK_SUB(opA->value.nativeObject.nativeInt64, opB->value.nativeObject.nativeInt64, &difference);
                    ZrCore_Value_InitAsInt(state, destination, difference);
                } else if (!execution_try_builtin_sub(state, destination, opA, opB)) {
                    PROTECT_E(state, callInfo, {
                        TZrBool succeeded = execution_invoke_frame_operator(
                                state, callInfo, currentFunction, base,
                                A1(instruction), B1(instruction), ZR_META_CALL_MAX_ARGUMENTS,
                                ZR_META_SUB, E(instruction), &ret);
                        RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                        if (!succeeded) {
                            OPERATOR_FAILED("-");
                        }
                    });
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_INT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_SUB_INT_BODY();
            }
            DONE_FAST(1);
#endif
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_INT_PLAIN_DEST: {
                EXECUTE_SUB_INT_BODY_PLAIN_DEST();
            }
            DONE_FAST(1);
#endif
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_INT_CONST: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_SUB_INT_CONST_BODY();
            }
            DONE_FAST(1);
#endif
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_INT_CONST_PLAIN_DEST: {
                EXECUTE_SUB_INT_CONST_BODY_PLAIN_DEST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUB_INT) {
                EXECUTE_SUB_INT_BODY();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SUB_INT_PLAIN_DEST) {
                EXECUTE_SUB_INT_BODY_PLAIN_DEST();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SUB_INT_CONST) {
                EXECUTE_SUB_INT_CONST_BODY();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SUB_INT_CONST_PLAIN_DEST) {
                EXECUTE_SUB_INT_CONST_BODY_PLAIN_DEST();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_SIGNED: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_TYPED_SIGNED_BINARY_BODY(CHECK_SUB);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUB_SIGNED) {
                EXECUTE_TYPED_SIGNED_BINARY_BODY(CHECK_SUB);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_SIGNED_PLAIN_DEST: {
                EXECUTE_TYPED_SIGNED_BINARY_BODY_PLAIN_DEST(CHECK_SUB);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUB_SIGNED_PLAIN_DEST) {
                EXECUTE_TYPED_SIGNED_BINARY_BODY_PLAIN_DEST(CHECK_SUB);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_SIGNED_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY(CHECK_SUB);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUB_SIGNED_CONST) {
                EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY(CHECK_SUB);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_SIGNED_CONST_PLAIN_DEST: {
                EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY_PLAIN_DEST(CHECK_SUB);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUB_SIGNED_CONST_PLAIN_DEST) {
                EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY_PLAIN_DEST(CHECK_SUB);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_SIGNED_LOAD_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_SUB_SIGNED_LOAD_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUB_SIGNED_LOAD_CONST) {
                EXECUTE_SUB_SIGNED_LOAD_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_SIGNED_LOAD_STACK_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_SUB_SIGNED_LOAD_STACK_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUB_SIGNED_LOAD_STACK_CONST) {
                EXECUTE_SUB_SIGNED_LOAD_STACK_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_UNSIGNED: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_UNSIGNED_BINARY_BODY(-);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUB_UNSIGNED) {
                EXECUTE_TYPED_UNSIGNED_BINARY_BODY(-);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_UNSIGNED_PLAIN_DEST: {
                EXECUTE_TYPED_UNSIGNED_BINARY_BODY_PLAIN_DEST(-);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUB_UNSIGNED_PLAIN_DEST) {
                EXECUTE_TYPED_UNSIGNED_BINARY_BODY_PLAIN_DEST(-);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_UNSIGNED_CONST: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY(-);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUB_UNSIGNED_CONST) {
                EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY(-);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_UNSIGNED_CONST_PLAIN_DEST: {
                EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY_PLAIN_DEST(-);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUB_UNSIGNED_CONST_PLAIN_DEST) {
                EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY_PLAIN_DEST(-);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUB_FLOAT:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(SUB_FLOAT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_LIKELY(ZR_VALUE_IS_TYPE_FLOAT(opA->type) && ZR_VALUE_IS_TYPE_FLOAT(opB->type))) {
                    TZrFloat64 result = opA->value.nativeObject.nativeDouble - opB->value.nativeObject.nativeDouble;
                    ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, destination);
                    ZR_VALUE_FAST_SET(destination, nativeDouble, result, ZR_VALUE_TYPE_DOUBLE);
                } else {
                    SAVE_STATE(state, callInfo);
                    execution_apply_binary_numeric_float_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_SUB, destination, opA, opB, "SUB_FLOAT");
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL: {
                FAST_PREPARE_DESTINATION();
                goto LZrInstruction_MUL;
            }
#endif
            ZR_INSTRUCTION_LABEL(MUL) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (execution_try_builtin_mul_exact_numeric_fast(destination, opA, opB)) {
                    // Exact numeric pairs stay on the inline steady-state path.
                } else if (execution_try_builtin_mul_mixed_numeric_fast(destination, opA, opB)) {
                    // Mixed numeric integral/bool pairs stay off the meta fallback path.
                } else {
                    PROTECT_E(state, callInfo, {
                        TZrBool succeeded = execution_invoke_frame_operator(
                                state, callInfo, currentFunction, base,
                                A1(instruction), B1(instruction), ZR_META_CALL_MAX_ARGUMENTS,
                                ZR_META_MUL, E(instruction), &ret);
                        RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                        if (!succeeded) {
                            OPERATOR_FAILED("*");
                        }
                    });
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_SIGNED: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_MUL_SIGNED_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MUL_SIGNED) {
                EXECUTE_MUL_SIGNED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_SIGNED_PLAIN_DEST: {
                EXECUTE_MUL_SIGNED_BODY_PLAIN_DEST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MUL_SIGNED_PLAIN_DEST) {
                EXECUTE_MUL_SIGNED_BODY_PLAIN_DEST();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_SIGNED_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_MUL_SIGNED_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MUL_SIGNED_CONST) {
                EXECUTE_MUL_SIGNED_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_SIGNED_CONST_PLAIN_DEST: {
                EXECUTE_MUL_SIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MUL_SIGNED_CONST_PLAIN_DEST) {
                EXECUTE_MUL_SIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_SIGNED_LOAD_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_MUL_SIGNED_LOAD_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MUL_SIGNED_LOAD_CONST) {
                EXECUTE_MUL_SIGNED_LOAD_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_SIGNED_LOAD_STACK_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_MUL_SIGNED_LOAD_STACK_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MUL_SIGNED_LOAD_STACK_CONST) {
                EXECUTE_MUL_SIGNED_LOAD_STACK_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_SIGNED_LOAD_STACK: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_MUL_SIGNED_LOAD_STACK_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MUL_SIGNED_LOAD_STACK) {
                EXECUTE_MUL_SIGNED_LOAD_STACK_BODY();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(MUL_UNSIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type)) {
                    ALGORITHM_2(nativeUInt64, *, ZR_VALUE_TYPE_UINT64);
                } else {
                    execution_try_binary_numeric_float_fallback_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_MUL, destination, opA, opB, "MUL_UNSIGNED");
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_UNSIGNED_PLAIN_DEST: {
                const SZrTypeValue *leftValue__ = FRAME_VALUE_SLOT(A1(instruction));
                const SZrTypeValue *rightValue__ = FRAME_VALUE_SLOT(B1(instruction));
                SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(leftValue__->type) &&
                          ZR_VALUE_IS_TYPE_UNSIGNED_INT(rightValue__->type));
                EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,
                                                nativeUInt64,
                                                leftValue__->value.nativeObject.nativeUInt64 *
                                                        rightValue__->value.nativeObject.nativeUInt64,
                                                leftValue__->type);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MUL_UNSIGNED_PLAIN_DEST) {
                const SZrTypeValue *leftValue__ = FRAME_VALUE_SLOT(A1(instruction));
                const SZrTypeValue *rightValue__ = FRAME_VALUE_SLOT(B1(instruction));
                SZrTypeValue *plainDestination__ = FRAME_VALUE_SLOT(E(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_UNSIGNED_INT(leftValue__->type) &&
                          ZR_VALUE_IS_TYPE_UNSIGNED_INT(rightValue__->type));
                EXECUTION_STORE_PLAIN_DIRECT_TO(plainDestination__,
                                                nativeUInt64,
                                                leftValue__->value.nativeObject.nativeUInt64 *
                                                        rightValue__->value.nativeObject.nativeUInt64,
                                                leftValue__->type);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_UNSIGNED_CONST: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_MUL_UNSIGNED_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MUL_UNSIGNED_CONST) {
                EXECUTE_MUL_UNSIGNED_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_UNSIGNED_CONST_PLAIN_DEST: {
                EXECUTE_MUL_UNSIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MUL_UNSIGNED_CONST_PLAIN_DEST) {
                EXECUTE_MUL_UNSIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_FLOAT:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(MUL_FLOAT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_LIKELY(ZR_VALUE_IS_TYPE_FLOAT(opA->type) && ZR_VALUE_IS_TYPE_FLOAT(opB->type))) {
                    TZrFloat64 result = opA->value.nativeObject.nativeDouble * opB->value.nativeObject.nativeDouble;
                    ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, destination);
                    ZR_VALUE_FAST_SET(destination, nativeDouble, result, ZR_VALUE_TYPE_DOUBLE);
                } else {
                    SAVE_STATE(state, callInfo);
                    execution_apply_binary_numeric_float_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_MUL, destination, opA, opB, "MUL_FLOAT");
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MUL_FLOAT_CONST:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(MUL_FLOAT_CONST) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = CONST(B1(instruction));
                if (ZR_LIKELY(ZR_VALUE_IS_TYPE_FLOAT(opA->type) && ZR_VALUE_IS_TYPE_FLOAT(opB->type))) {
                    TZrFloat64 result = opA->value.nativeObject.nativeDouble * opB->value.nativeObject.nativeDouble;
                    ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, destination);
                    ZR_VALUE_FAST_SET(destination, nativeDouble, result, ZR_VALUE_TYPE_DOUBLE);
                } else {
                    SAVE_STATE(state, callInfo);
                    execution_apply_binary_numeric_float_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_MUL, destination, opA, opB, "MUL_FLOAT_CONST");
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_NEG_SIGNED: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_TYPED_NEG_SIGNED_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(NEG_SIGNED) {
                EXECUTE_TYPED_NEG_SIGNED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_NEG_FLOAT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_NEG_FLOAT_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(NEG_FLOAT) {
                EXECUTE_TYPED_NEG_FLOAT_BODY();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(NEG) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type)) {
                    ZR_VALUE_FAST_SET(destination,
                                      nativeInt64,
                                      ZrCore_Integer_Negate(state, opA->value.nativeObject.nativeInt64),
                                      opA->type);
                } else if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type)) {
                    ZrCore_Value_InitAsInt(state, destination, ZrCore_Integer_NegateUnsigned(state, opA->value.nativeObject.nativeUInt64));
                } else if (ZR_VALUE_IS_TYPE_FLOAT(opA->type)) {
                    ZR_VALUE_FAST_SET(destination,
                                      nativeDouble,
                                      -opA->value.nativeObject.nativeDouble,
                                      opA->type);
                } else {
                    PROTECT_E(state, callInfo, {
                        TZrBool succeeded = execution_invoke_frame_operator(
                                state, callInfo, currentFunction, base,
                                A1(instruction), 0u, ZR_META_CALL_UNARY_ARGUMENT_COUNT,
                                ZR_META_NEG, E(instruction), &ret);
                        RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                        if (!succeeded) {
                            OPERATOR_FAILED("-");
                        }
                    });
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(DIV) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                const char *fault;
                if (execution_try_builtin_div(state, destination, opA, opB, &fault)) {
                    if (fault != NULL) {
                        SAVE_STATE(state, callInfo);
                        ZrCore_Debug_RunError(state, "%s", fault);
                    }
                } else {
                    PROTECT_E(state, callInfo, {
                        TZrBool succeeded = execution_invoke_frame_operator(state, callInfo, currentFunction, base,
                                A1(instruction), B1(instruction), ZR_META_CALL_MAX_ARGUMENTS,
                                ZR_META_DIV, E(instruction), &ret);
                        if (!succeeded) OPERATOR_FAILED("/");
                    });
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DIV_SIGNED:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(DIV_SIGNED) {
                EXECUTE_DIV_SIGNED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DIV_SIGNED_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_DIV_SIGNED_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(DIV_SIGNED_CONST) {
                EXECUTE_DIV_SIGNED_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DIV_SIGNED_CONST_PLAIN_DEST: {
                EXECUTE_DIV_SIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(DIV_SIGNED_CONST_PLAIN_DEST) {
                EXECUTE_DIV_SIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DIV_SIGNED_LOAD_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_DIV_SIGNED_LOAD_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(DIV_SIGNED_LOAD_CONST) {
                EXECUTE_DIV_SIGNED_LOAD_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DIV_SIGNED_LOAD_STACK_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_DIV_SIGNED_LOAD_STACK_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(DIV_SIGNED_LOAD_STACK_CONST) {
                EXECUTE_DIV_SIGNED_LOAD_STACK_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DIV_UNSIGNED:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(DIV_UNSIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type)) {
                    SAVE_STATE(state, callInfo); // error: divide by zero
                    if (ZR_UNLIKELY(opB->value.nativeObject.nativeUInt64 == 0)) {
                        // ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_RUNTIME_ERROR);
                        ZrCore_Debug_RunError(state, "divide by zero");
                    }
                    ALGORITHM_2(nativeUInt64, /, ZR_VALUE_TYPE_UINT64);
                } else {
                    execution_try_binary_numeric_float_fallback_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_DIV, destination, opA, opB, "DIV_UNSIGNED");
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DIV_UNSIGNED_CONST: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_DIV_UNSIGNED_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(DIV_UNSIGNED_CONST) {
                EXECUTE_DIV_UNSIGNED_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DIV_UNSIGNED_CONST_PLAIN_DEST: {
                EXECUTE_DIV_UNSIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(DIV_UNSIGNED_CONST_PLAIN_DEST) {
                EXECUTE_DIV_UNSIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DIV_FLOAT:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(DIV_FLOAT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_LIKELY(ZR_VALUE_IS_TYPE_FLOAT(opA->type) && ZR_VALUE_IS_TYPE_FLOAT(opB->type))) {
                    TZrFloat64 result = opA->value.nativeObject.nativeDouble / opB->value.nativeObject.nativeDouble;
                    ZrCore_Value_PrepareDestinationForOverwriteNoProfile(state, destination);
                    ZR_VALUE_FAST_SET(destination, nativeDouble, result, ZR_VALUE_TYPE_DOUBLE);
                } else {
                    SAVE_STATE(state, callInfo);
                    execution_apply_binary_numeric_float_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_DIV, destination, opA, opB, "DIV_FLOAT");
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MOD: {
                FAST_PREPARE_DESTINATION();
                goto LZrInstruction_MOD;
            }
#endif
            ZR_INSTRUCTION_LABEL(MOD) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if ((ZR_VALUE_IS_TYPE_NUMBER(opA->type) || ZR_VALUE_IS_TYPE_BOOL(opA->type)) &&
                    (ZR_VALUE_IS_TYPE_NUMBER(opB->type) || ZR_VALUE_IS_TYPE_BOOL(opB->type))) {
                    TZrBool divisorWasZero = ZR_FALSE;

                    if (execution_try_builtin_mod_exact_integer_fast(destination, opA, opB, &divisorWasZero)) {
                        if (ZR_UNLIKELY(divisorWasZero)) {
                            SAVE_STATE(state, callInfo); // error: modulo by zero
                            ZrCore_Debug_RunError(state, "modulo by zero");
                        }
                    } else if (ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type)) {
                        TZrInt64 dividend;
                        TZrInt64 divisor;

                        SAVE_STATE(state, callInfo); // error: modulo by zero
                        dividend = ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type)
                                           ? opA->value.nativeObject.nativeInt64
                                           : (TZrInt64)opA->value.nativeObject.nativeUInt64;
                        divisor = ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type)
                                          ? opB->value.nativeObject.nativeInt64
                                          : (TZrInt64)opB->value.nativeObject.nativeUInt64;
                        if (ZR_UNLIKELY(divisor == 0)) {
                            ZrCore_Debug_RunError(state, "modulo by zero");
                        }
                        if (ZR_UNLIKELY(divisor < 0)) {
                            divisor = -divisor;
                        }
                        ZrCore_Value_InitAsInt(state, destination, dividend % divisor);
                    } else {
                        execution_try_binary_numeric_float_fallback_or_raise(
                                state, ZR_EXEC_NUMERIC_FALLBACK_MOD, destination, opA, opB, "MOD");
                    }
                } else {
                    PROTECT_E(state, callInfo, {
                        TZrBool succeeded = execution_invoke_frame_operator(state, callInfo, currentFunction, base,
                                A1(instruction), B1(instruction), ZR_META_CALL_MAX_ARGUMENTS,
                                ZR_META_MOD, E(instruction), &ret);
                        if (!succeeded) OPERATOR_FAILED("%");
                    });
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MOD_SIGNED:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(MOD_SIGNED) {
                opA = SIGNED_FRAME_VALUE_SLOT(A1(instruction));
                opB = SIGNED_FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type)) {
                    SAVE_STATE(state, callInfo); // error: modulo by zero
                    if (ZR_UNLIKELY(opB->value.nativeObject.nativeInt64 == 0)) {
                        ZrCore_Debug_RunError(state, "modulo by zero");
                    }
                    TZrInt64 divisor = opB->value.nativeObject.nativeInt64;
                    if (ZR_UNLIKELY(divisor < 0)) {
                        divisor = -divisor;
                    }
                    ALGORITHM_CONST_2(nativeInt64, %, ZR_VALUE_TYPE_INT64, divisor);
                } else {
                    execution_try_binary_numeric_float_fallback_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_MOD, destination, opA, opB, "MOD_SIGNED");
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MOD_SIGNED_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_MOD_SIGNED_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MOD_SIGNED_CONST) {
                EXECUTE_MOD_SIGNED_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MOD_SIGNED_CONST_PLAIN_DEST: {
                EXECUTE_MOD_SIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MOD_SIGNED_CONST_PLAIN_DEST) {
                EXECUTE_MOD_SIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MOD_SIGNED_LOAD_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_MOD_SIGNED_LOAD_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MOD_SIGNED_LOAD_CONST) {
                EXECUTE_MOD_SIGNED_LOAD_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MOD_SIGNED_LOAD_STACK_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_MOD_SIGNED_LOAD_STACK_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MOD_SIGNED_LOAD_STACK_CONST) {
                EXECUTE_MOD_SIGNED_LOAD_STACK_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MOD_UNSIGNED:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(MOD_UNSIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type)) {
                    SAVE_STATE(state, callInfo); // error: modulo by zero
                    if (opB->value.nativeObject.nativeUInt64 == 0) {
                        ZrCore_Debug_RunError(state, "modulo by zero");
                    }
                    ALGORITHM_2(nativeUInt64, %, ZR_VALUE_TYPE_UINT64);
                } else {
                    execution_try_binary_numeric_float_fallback_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_MOD, destination, opA, opB, "MOD_UNSIGNED");
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MOD_UNSIGNED_CONST: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_MOD_UNSIGNED_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MOD_UNSIGNED_CONST) {
                EXECUTE_MOD_UNSIGNED_CONST_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_MOD_UNSIGNED_CONST_PLAIN_DEST: {
                EXECUTE_MOD_UNSIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(MOD_UNSIGNED_CONST_PLAIN_DEST) {
                EXECUTE_MOD_UNSIGNED_CONST_BODY_PLAIN_DEST();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(MOD_FLOAT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                execution_apply_binary_numeric_float_or_raise(
                        state, ZR_EXEC_NUMERIC_FALLBACK_MOD, destination, opA, opB, "MOD_FLOAT");
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(POW) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type)) {
                    TZrInt64 lhs = opA->value.nativeObject.nativeInt64, rhs = opB->value.nativeObject.nativeInt64;
                    if (lhs == 0 && rhs <= 0) ZrCore_Debug_RunError(state, "power domain error");
                    ZrCore_Value_InitAsInt(state, destination, ZrCore_Math_IntPower(lhs, rhs));
                } else {
                    PROTECT_E(state, callInfo, {
                        TZrBool succeeded = execution_invoke_frame_operator(state, callInfo, currentFunction, base,
                                A1(instruction), B1(instruction), ZR_META_CALL_MAX_ARGUMENTS,
                                ZR_META_POW, E(instruction), &ret);
                        if (!succeeded) OPERATOR_FAILED("**");
                    });
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(POW_SIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type)) {
                    SAVE_STATE(state, callInfo); // error: power domain error
                    TZrInt64 valueA = opA->value.nativeObject.nativeInt64;
                    TZrInt64 valueB = opB->value.nativeObject.nativeInt64;
                    if (ZR_UNLIKELY(valueA == 0 && valueB <= 0)) {
                        ZrCore_Debug_RunError(state, "power domain error");
                    }
                    if (ZR_UNLIKELY(valueA < 0)) {
                        ZrCore_Debug_RunError(state, "power domain error");
                    }
                    ALGORITHM_FUNC_2(nativeInt64, ZrCore_Math_IntPower, ZR_VALUE_TYPE_INT64);
                } else {
                    execution_try_binary_numeric_float_fallback_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_POW, destination, opA, opB, "POW_SIGNED");
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(POW_UNSIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type)) {
                    SAVE_STATE(state, callInfo); // error: power domain error
                    TZrUInt64 valueA = opA->value.nativeObject.nativeUInt64;
                    TZrUInt64 valueB = opB->value.nativeObject.nativeUInt64;
                    if (ZR_UNLIKELY(valueA == 0 && valueB == 0)) {
                        ZrCore_Debug_RunError(state, "power domain error");
                    }
                    ALGORITHM_FUNC_2(nativeUInt64, ZrCore_Math_UIntPower, ZR_VALUE_TYPE_UINT64);
                } else {
                    execution_try_binary_numeric_float_fallback_or_raise(
                            state, ZR_EXEC_NUMERIC_FALLBACK_POW, destination, opA, opB, "POW_UNSIGNED");
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(POW_FLOAT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                execution_apply_binary_numeric_float_or_raise(
                        state, ZR_EXEC_NUMERIC_FALLBACK_POW, destination, opA, opB, "POW_FLOAT");
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SHIFT_LEFT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type)) {
                    TZrInt64 lhs = opA->value.nativeObject.nativeInt64, rhs = opB->value.nativeObject.nativeInt64;
                    ZrCore_Value_InitAsInt(state, destination, ZrCore_Integer_ShiftLeft(lhs, (TZrUInt64)rhs));
                } else {
                    PROTECT_E(state, callInfo, {
                        TZrBool succeeded = execution_invoke_frame_operator(state, callInfo, currentFunction, base,
                                A1(instruction), B1(instruction), ZR_META_CALL_MAX_ARGUMENTS,
                                ZR_META_SHIFT_LEFT, E(instruction), &ret);
                        if (!succeeded) OPERATOR_FAILED("<<");
                    });
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SHIFT_LEFT_INT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type));
                EXECUTION_STORE_PLAIN_REUSE(nativeInt64, ZrCore_Integer_ShiftLeft(opA->value.nativeObject.nativeInt64, opB->value.nativeObject.nativeUInt64), ZR_VALUE_TYPE_INT64);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SHIFT_RIGHT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type)) {
                    TZrInt64 lhs = opA->value.nativeObject.nativeInt64, rhs = opB->value.nativeObject.nativeInt64;
                    ZrCore_Value_InitAsInt(state, destination, ZrCore_Integer_ShiftRight(lhs, (TZrUInt64)rhs));
                } else {
                    PROTECT_E(state, callInfo, {
                        TZrBool succeeded = execution_invoke_frame_operator(state, callInfo, currentFunction, base,
                                A1(instruction), B1(instruction), ZR_META_CALL_MAX_ARGUMENTS,
                                ZR_META_SHIFT_RIGHT, E(instruction), &ret);
                        if (!succeeded) OPERATOR_FAILED(">>");
                    });
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SHIFT_RIGHT_INT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type));
                EXECUTION_STORE_PLAIN_REUSE(nativeInt64, ZrCore_Integer_ShiftRight(opA->value.nativeObject.nativeInt64, opB->value.nativeObject.nativeUInt64), ZR_VALUE_TYPE_INT64);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(LOGICAL_NOT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (ZR_VALUE_IS_TYPE_NULL(opA->type)) {
                    ZR_VALUE_FAST_SET(destination, nativeBool, ZR_TRUE, ZR_VALUE_TYPE_BOOL);
                } else if (ZR_VALUE_IS_TYPE_BOOL(opA->type)) {
                    ALGORITHM_1(nativeBool, !, ZR_VALUE_TYPE_BOOL);
                } else if (ZR_VALUE_IS_TYPE_INT(opA->type)) {
                    ZR_VALUE_FAST_SET(destination,
                                      nativeBool,
                                      opA->value.nativeObject.nativeInt64 == 0,
                                      ZR_VALUE_TYPE_BOOL);
                } else if (ZR_VALUE_IS_TYPE_FLOAT(opA->type)) {
                    ZR_VALUE_FAST_SET(destination,
                                      nativeBool,
                                      opA->value.nativeObject.nativeDouble == 0,
                                      ZR_VALUE_TYPE_BOOL);
                } else {
                    ZR_VALUE_FAST_SET(destination, nativeBool, ZR_FALSE, ZR_VALUE_TYPE_BOOL);
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_NOT_BOOL: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_LOGICAL_NOT_BOOL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_NOT_BOOL) {
                EXECUTE_TYPED_LOGICAL_NOT_BOOL_BODY();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(LOGICAL_AND) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_BOOL(opA->type) && ZR_VALUE_IS_TYPE_BOOL(opB->type));
                ALGORITHM_2(nativeBool, &&, ZR_VALUE_TYPE_BOOL);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(LOGICAL_OR) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_BOOL(opA->type) && ZR_VALUE_IS_TYPE_BOOL(opB->type));
                ALGORITHM_2(nativeBool, ||, ZR_VALUE_TYPE_BOOL);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_GREATER_SIGNED:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_GREATER_SIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type));
                ALGORITHM_CVT_2(nativeBool, nativeInt64, >, ZR_VALUE_TYPE_BOOL);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_GREATER_UNSIGNED:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_GREATER_UNSIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type));
                ALGORITHM_CVT_2(nativeBool, nativeUInt64, >, ZR_VALUE_TYPE_BOOL);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_GREATER_FLOAT:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_GREATER_FLOAT) {
                EXECUTE_NUMERIC_COMPARE_BODY(>, ZR_EXEC_NUMERIC_COMPARE_GREATER, "LOGICAL_GREATER_FLOAT");
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_LESS_SIGNED:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_LESS_SIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type));
                ALGORITHM_CVT_2(nativeBool, nativeInt64, <, ZR_VALUE_TYPE_BOOL);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_LESS_UNSIGNED:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_LESS_UNSIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type));
                ALGORITHM_CVT_2(nativeBool, nativeUInt64, <, ZR_VALUE_TYPE_BOOL);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_LESS_FLOAT:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_LESS_FLOAT) {
                EXECUTE_NUMERIC_COMPARE_BODY(<, ZR_EXEC_NUMERIC_COMPARE_LESS, "LOGICAL_LESS_FLOAT");
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(LOGICAL_EQUAL) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                TZrBool result = ZrCore_Value_LogicalEqual(state, opA, opB);
                ZR_VALUE_FAST_SET(destination, nativeBool, result, ZR_VALUE_TYPE_BOOL);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(LOGICAL_NOT_EQUAL) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                TZrBool result = !ZrCore_Value_LogicalEqual(state, opA, opB);
                ZR_VALUE_FAST_SET(destination, nativeBool, result, ZR_VALUE_TYPE_BOOL);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_EQUAL_BOOL: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_EQUALITY_BOOL_BODY(ZR_FALSE);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_EQUAL_BOOL) {
                EXECUTE_TYPED_EQUALITY_BOOL_BODY(ZR_FALSE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_NOT_EQUAL_BOOL: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_EQUALITY_BOOL_BODY(ZR_TRUE);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_NOT_EQUAL_BOOL) {
                EXECUTE_TYPED_EQUALITY_BOOL_BODY(ZR_TRUE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_EQUAL_SIGNED: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_TYPED_EQUALITY_SIGNED_BODY(ZR_FALSE);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_EQUAL_SIGNED) {
                EXECUTE_TYPED_EQUALITY_SIGNED_BODY(ZR_FALSE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_EQUAL_SIGNED_CONST: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_TYPED_EQUALITY_SIGNED_CONST_BODY(ZR_FALSE);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_EQUAL_SIGNED_CONST) {
                EXECUTE_TYPED_EQUALITY_SIGNED_CONST_BODY(ZR_FALSE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_NOT_EQUAL_SIGNED: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_TYPED_EQUALITY_SIGNED_BODY(ZR_TRUE);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_NOT_EQUAL_SIGNED) {
                EXECUTE_TYPED_EQUALITY_SIGNED_BODY(ZR_TRUE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_EQUAL_UNSIGNED: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_EQUALITY_UNSIGNED_BODY(ZR_FALSE);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_EQUAL_UNSIGNED) {
                EXECUTE_TYPED_EQUALITY_UNSIGNED_BODY(ZR_FALSE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_NOT_EQUAL_UNSIGNED: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_EQUALITY_UNSIGNED_BODY(ZR_TRUE);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_NOT_EQUAL_UNSIGNED) {
                EXECUTE_TYPED_EQUALITY_UNSIGNED_BODY(ZR_TRUE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_EQUAL_FLOAT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_EQUALITY_FLOAT_BODY(ZR_FALSE);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_EQUAL_FLOAT) {
                EXECUTE_TYPED_EQUALITY_FLOAT_BODY(ZR_FALSE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_NOT_EQUAL_FLOAT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_EQUALITY_FLOAT_BODY(ZR_TRUE);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_NOT_EQUAL_FLOAT) {
                EXECUTE_TYPED_EQUALITY_FLOAT_BODY(ZR_TRUE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_EQUAL_STRING: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_EQUALITY_STRING_BODY(ZR_FALSE);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_EQUAL_STRING) {
                EXECUTE_TYPED_EQUALITY_STRING_BODY(ZR_FALSE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_NOT_EQUAL_STRING: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_TYPED_EQUALITY_STRING_BODY(ZR_TRUE);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_NOT_EQUAL_STRING) {
                EXECUTE_TYPED_EQUALITY_STRING_BODY(ZR_TRUE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_GREATER_EQUAL_SIGNED:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_GREATER_EQUAL_SIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_SIGNED_INT(opA->type) && ZR_VALUE_IS_TYPE_SIGNED_INT(opB->type));
                ALGORITHM_CVT_2(nativeBool, nativeInt64, >=, ZR_VALUE_TYPE_BOOL);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_GREATER_EQUAL_UNSIGNED:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_GREATER_EQUAL_UNSIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type));
                ALGORITHM_CVT_2(nativeBool, nativeUInt64, >=, ZR_VALUE_TYPE_BOOL);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_GREATER_EQUAL_FLOAT:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_GREATER_EQUAL_FLOAT) {
                EXECUTE_NUMERIC_COMPARE_BODY(>=, ZR_EXEC_NUMERIC_COMPARE_GREATER_EQUAL, "LOGICAL_GREATER_EQUAL_FLOAT");
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_LESS_EQUAL_SIGNED: {
                FAST_PREPARE_SIGNED_DESTINATION();
                EXECUTE_LOGICAL_LESS_EQUAL_SIGNED_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_LESS_EQUAL_SIGNED) {
                EXECUTE_LOGICAL_LESS_EQUAL_SIGNED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_LESS_EQUAL_UNSIGNED:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_LESS_EQUAL_UNSIGNED) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type));
                ALGORITHM_CVT_2(nativeBool, nativeUInt64, <=, ZR_VALUE_TYPE_BOOL);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_LOGICAL_LESS_EQUAL_FLOAT:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(LOGICAL_LESS_EQUAL_FLOAT) {
                EXECUTE_NUMERIC_COMPARE_BODY(<=, ZR_EXEC_NUMERIC_COMPARE_LESS_EQUAL, "LOGICAL_LESS_EQUAL_FLOAT");
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_BITWISE_NOT:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(BITWISE_NOT) {
                EXECUTE_BITWISE_NOT_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_BITWISE_AND:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(BITWISE_AND) {
                EXECUTE_BITWISE_BINARY_BODY(&);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_BITWISE_OR:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(BITWISE_OR) {
                EXECUTE_BITWISE_BINARY_BODY(|);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_BITWISE_XOR: {
                FAST_PREPARE_DESTINATION();
                goto LZrInstruction_BITWISE_XOR;
            }
#endif
            ZR_INSTRUCTION_LABEL(BITWISE_XOR) {
                EXECUTE_BITWISE_BINARY_BODY(^);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_BITWISE_SHIFT_LEFT:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(BITWISE_SHIFT_LEFT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type));
                if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type) || ZR_VALUE_IS_TYPE_UNSIGNED_INT(opB->type)) {
                    EXECUTION_STORE_PLAIN_REUSE(nativeUInt64,
                            EXECUTION_INTEGRAL_VALUE_AS_U64(opA) << (EXECUTION_INTEGRAL_VALUE_AS_U64(opB) & 63u),
                            ZR_VALUE_TYPE_UINT64);
                } else {
                    EXECUTION_STORE_PLAIN_REUSE(nativeInt64,
                            ZrCore_Integer_ShiftLeft(opA->value.nativeObject.nativeInt64, (TZrUInt64)opB->value.nativeObject.nativeInt64),
                            ZR_VALUE_TYPE_INT64);
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_BITWISE_SHIFT_RIGHT:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(BITWISE_SHIFT_RIGHT) {
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                EXECUTION_REQUIRE_OPERANDS(ZR_VALUE_IS_TYPE_INT(opA->type) && ZR_VALUE_IS_TYPE_INT(opB->type));
                if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type) || ZR_VALUE_IS_TYPE_UNSIGNED_INT(opB->type)) {
                    EXECUTION_STORE_PLAIN_REUSE(nativeUInt64,
                            EXECUTION_INTEGRAL_VALUE_AS_U64(opA) >> (EXECUTION_INTEGRAL_VALUE_AS_U64(opB) & 63u),
                            ZR_VALUE_TYPE_UINT64);
                } else {
                    EXECUTION_STORE_PLAIN_REUSE(nativeInt64,
                            ZrCore_Integer_ShiftRight(opA->value.nativeObject.nativeInt64, (TZrUInt64)opB->value.nativeObject.nativeInt64),
                            ZR_VALUE_TYPE_INT64);
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_FUNCTION_CALL_NO_ARGS: {
                EXECUTE_SUPER_FUNCTION_CALL_NO_ARGS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_FUNCTION_CALL_NO_ARGS) {
                EXECUTE_SUPER_FUNCTION_CALL_NO_ARGS_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_KNOWN_VM_CALL_NO_ARGS: {
                EXECUTE_SUPER_KNOWN_VM_CALL_NO_ARGS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_KNOWN_VM_CALL_NO_ARGS) {
                EXECUTE_SUPER_KNOWN_VM_CALL_NO_ARGS_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_KNOWN_NATIVE_CALL_NO_ARGS: {
                EXECUTE_SUPER_KNOWN_NATIVE_CALL_NO_ARGS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_KNOWN_NATIVE_CALL_NO_ARGS) {
                EXECUTE_SUPER_KNOWN_NATIVE_CALL_NO_ARGS_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_FUNCTION_TAIL_CALL_NO_ARGS: {
                EXECUTE_SUPER_FUNCTION_TAIL_CALL_NO_ARGS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_FUNCTION_TAIL_CALL_NO_ARGS) {
                EXECUTE_SUPER_FUNCTION_TAIL_CALL_NO_ARGS_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS: {
                EXECUTE_SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS) {
                EXECUTE_SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS: {
                EXECUTE_SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS) {
                EXECUTE_SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_FUNCTION_CALL: {
                EXECUTE_FUNCTION_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(FUNCTION_CALL) {
                EXECUTE_FUNCTION_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
            {
                EXECUTE_FUNCTION_CALL_SPREAD_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(FUNCTION_CALL_SPREAD) {
                EXECUTE_FUNCTION_CALL_SPREAD_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_KNOWN_VM_CALL: {
                EXECUTE_KNOWN_VM_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(KNOWN_VM_CALL) {
                EXECUTE_KNOWN_VM_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_KNOWN_VM_MEMBER_CALL: {
                EXECUTE_KNOWN_VM_MEMBER_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(KNOWN_VM_MEMBER_CALL) {
                EXECUTE_KNOWN_VM_MEMBER_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_KNOWN_VM_MEMBER_CALL_LOAD1_U8: {
                EXECUTE_KNOWN_VM_MEMBER_CALL_LOAD1_U8_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(KNOWN_VM_MEMBER_CALL_LOAD1_U8) {
                EXECUTE_KNOWN_VM_MEMBER_CALL_LOAD1_U8_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_KNOWN_NATIVE_CALL: {
                EXECUTE_KNOWN_NATIVE_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(KNOWN_NATIVE_CALL) {
                EXECUTE_KNOWN_NATIVE_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_KNOWN_NATIVE_MEMBER_CALL: {
                EXECUTE_KNOWN_NATIVE_MEMBER_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(KNOWN_NATIVE_MEMBER_CALL) {
                EXECUTE_KNOWN_NATIVE_MEMBER_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_KNOWN_NATIVE_MEMBER_CALL_RECV_U8: {
                EXECUTE_KNOWN_NATIVE_MEMBER_CALL_RECV_U8_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(KNOWN_NATIVE_MEMBER_CALL_RECV_U8) {
                EXECUTE_KNOWN_NATIVE_MEMBER_CALL_RECV_U8_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_DYN_CALL_NO_ARGS: {
                EXECUTE_SUPER_DYN_CALL_NO_ARGS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_DYN_CALL_NO_ARGS) {
                EXECUTE_SUPER_DYN_CALL_NO_ARGS_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_DYN_CALL_CACHED: {
                EXECUTE_SUPER_DYN_CALL_CACHED_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_DYN_CALL_CACHED) {
                EXECUTE_SUPER_DYN_CALL_CACHED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_DYN_TAIL_CALL_NO_ARGS: {
                EXECUTE_SUPER_DYN_TAIL_CALL_NO_ARGS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_DYN_TAIL_CALL_NO_ARGS) {
                EXECUTE_SUPER_DYN_TAIL_CALL_NO_ARGS_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_DYN_TAIL_CALL_CACHED: {
                EXECUTE_SUPER_DYN_TAIL_CALL_CACHED_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_DYN_TAIL_CALL_CACHED) {
                EXECUTE_SUPER_DYN_TAIL_CALL_CACHED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DYN_CALL: {
                EXECUTE_DYN_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(DYN_CALL) {
                EXECUTE_DYN_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DYN_TAIL_CALL: {
                EXECUTE_DYN_TAIL_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(DYN_TAIL_CALL) {
                EXECUTE_DYN_TAIL_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_META_CALL_NO_ARGS: {
                EXECUTE_SUPER_META_CALL_NO_ARGS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_META_CALL_NO_ARGS) {
                EXECUTE_SUPER_META_CALL_NO_ARGS_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_META_CALL_CACHED: {
                EXECUTE_SUPER_META_CALL_CACHED_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_META_CALL_CACHED) {
                EXECUTE_SUPER_META_CALL_CACHED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_META_TAIL_CALL_NO_ARGS: {
                EXECUTE_SUPER_META_TAIL_CALL_NO_ARGS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_META_TAIL_CALL_NO_ARGS) {
                EXECUTE_SUPER_META_TAIL_CALL_NO_ARGS_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_META_TAIL_CALL_CACHED: {
                EXECUTE_SUPER_META_TAIL_CALL_CACHED_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_META_TAIL_CALL_CACHED) {
                EXECUTE_SUPER_META_TAIL_CALL_CACHED_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_META_CALL: {
                EXECUTE_META_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(META_CALL) {
                EXECUTE_META_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_META_TAIL_CALL: {
                EXECUTE_META_TAIL_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(META_TAIL_CALL) {
                EXECUTE_META_TAIL_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_FUNCTION_TAIL_CALL: {
                EXECUTE_FUNCTION_TAIL_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(FUNCTION_TAIL_CALL) {
                EXECUTE_FUNCTION_TAIL_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_KNOWN_VM_TAIL_CALL: {
                EXECUTE_KNOWN_VM_TAIL_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(KNOWN_VM_TAIL_CALL) {
                EXECUTE_KNOWN_VM_TAIL_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_KNOWN_NATIVE_TAIL_CALL: {
                EXECUTE_KNOWN_NATIVE_TAIL_CALL_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(KNOWN_NATIVE_TAIL_CALL) {
                EXECUTE_KNOWN_NATIVE_TAIL_CALL_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_FUNCTION_RETURN: {
                EXECUTE_FUNCTION_RETURN_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(FUNCTION_RETURN) {
                EXECUTE_FUNCTION_RETURN_BODY();
            }

        LZrReturn: {
            // return from vm
            if (callInfo->callStatus & ZR_CALL_STATUS_CREATE_FRAME) {
                goto LZrExecutionDone;
            } else {
                callInfo = callInfo->previous;
                goto LZrReturning;
            }
        }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_GETUPVAL:
#endif
            ZR_INSTRUCTION_LABEL(GETUPVAL) {
                // GETUPVAL 指令格式：
                // operandExtra (E) = destination slot
                // operand1[0] (A1) = upvalue index
                // operand1[1] (B1) = 未使用
                TZrSize upvalueIndex = A1(instruction);
                SZrTypeValue *upvalueDestination = FRAME_VALUE_SLOT(E(instruction));
                SZrClosure *currentClosure = execution_get_current_vm_closure_no_profile(state, base);
                if (ZR_UNLIKELY(upvalueIndex >= currentClosure->closureValueCount)) {
                    ZrCore_Debug_RunError(state, "upvalue index out of range");
                }
                SZrClosureValue *closureValue = currentClosure->closureValuesExtend[upvalueIndex];
                if (ZR_UNLIKELY(closureValue == ZR_NULL)) {
                    // 如果闭包值为 NULL，尝试初始化（这可能是第一次访问）
                    // 注意：这不应该发生在正常执行中，但为了测试的兼容性，我们允许这种情况
                    ZrCore_Debug_RunError(state, "upvalue is null - closure values may not be initialized");
                }
                ZrCore_Value_Copy(state, upvalueDestination, execution_get_closure_value_no_profile(closureValue));
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SETUPVAL:
#endif
            ZR_INSTRUCTION_LABEL(SETUPVAL) {
                // SETUPVAL 指令格式：
                // operandExtra (E) = source slot (destination)
                // operand1[0] (A1) = upvalue index
                // operand1[1] (B1) = 未使用
                TZrSize upvalueIndex = A1(instruction);
                SZrClosure *currentClosure = execution_get_current_vm_closure_no_profile(state, base);
                if (ZR_UNLIKELY(upvalueIndex >= currentClosure->closureValueCount)) {
                    ZrCore_Debug_RunError(state, "upvalue index out of range");
                }
                SZrClosureValue *closureValue = currentClosure->closureValuesExtend[upvalueIndex];
                if (ZR_UNLIKELY(closureValue == ZR_NULL)) {
                    ZrCore_Debug_RunError(state, "upvalue is null");
                }
                SZrTypeValue *target = execution_get_closure_value_no_profile(closureValue);
                SZrTypeValue *source = FRAME_VALUE_SLOT(E(instruction));
                ZrCore_Value_Copy(state, target, source);
                ZrCore_Value_Barrier(state, ZR_CAST_RAW_OBJECT_AS_SUPER(currentClosure->closureValuesExtend[upvalueIndex]),
                               source);
            }
            DONE(1);

            ZR_INSTRUCTION_LABEL(GET_SUB_FUNCTION) {
                // GET_SUB_FUNCTION 指令格式：
                // operandExtra (E) = destSlot (destination已通过E(instruction)定义)
                // operand1[0] (A1) = childFunctionIndex (子函数在 childFunctionList 中的索引)
                // operand1[1] (B1) = 0 (未使用)
                // GET_SUB_FUNCTION 用于从父函数的 childFunctionList 中通过索引获取子函数并压入栈
                // 这是编译时确定的静态索引，运行时直接通过索引访问，无需名称查找
                // 注意：GET_SUB_FUNCTION 只操作函数类型（ZR_VALUE_TYPE_FUNCTION 或 ZR_VALUE_TYPE_CLOSURE）
                TZrSize childFunctionIndex = A1(instruction);
                
                // 获取父函数的 callInfo
                SZrCallInfo *parentCallInfo = callInfo->previous;
                TZrBool found = ZR_FALSE;
                SZrFunction *parentFunction = ZR_NULL;
                
                if (parentCallInfo != ZR_NULL) {
                    TZrBool isVM = ZR_CALL_INFO_IS_VM(parentCallInfo);
                    if (isVM) {
                        // 获取父函数的闭包和函数
                        SZrTypeValue *parentFunctionBaseValue = ZrCore_Stack_GetValue(parentCallInfo->functionBase.valuePointer);
                        if (parentFunctionBaseValue != ZR_NULL) {
                            // 类型检查：确保父函数是函数类型或闭包类型
                            if (parentFunctionBaseValue->type == ZR_VALUE_TYPE_FUNCTION ||
                                parentFunctionBaseValue->type == ZR_VALUE_TYPE_CLOSURE) {
                                parentFunction =
                                        execution_try_resolve_vm_metadata_function_fast(state,
                                                                                         parentFunctionBaseValue,
                                                                                         ZR_NULL);
                            } else {
                                ZrCore_Debug_RunError(state, "GET_SUB_FUNCTION: parent must be a function or closure");
                            }
                        }
                    } else {
                        // 如果不是 VM 调用，尝试从当前函数的闭包获取子函数
                        parentFunction = currentFunction;
                    }
                } else if (parentCallInfo == ZR_NULL) {
                    // 如果没有父函数的 callInfo，尝试从当前函数的闭包获取子函数
                    // 这适用于顶层函数或测试函数直接调用的情况
                    parentFunction = currentFunction;
                }
                
                // 从父函数获取子函数
                if (parentFunction != ZR_NULL) {
                    // 通过索引直接访问 childFunctionList
                    if (childFunctionIndex < parentFunction->childFunctionLength) {
                        SZrFunction *childFunction = &parentFunction->childFunctionList[childFunctionIndex];
                        if (childFunction != ZR_NULL &&
                            childFunction->super.type == ZR_RAW_OBJECT_TYPE_FUNCTION) {
                            SZrClosureValue **parentClosureValues =
                                    closure != ZR_NULL ? closure->closureValuesExtend : ZR_NULL;
                            execution_push_closure_to_effective_destination_no_profile(state,
                                                                                       childFunction,
                                                                                       parentClosureValues,
                                                                                       base,
                                                                                       BASE(E(instruction)),
                                                                                       destination);
                            found = ZR_TRUE;
                        }
                    }
                }
                
                // 如果没找到，返回 null
                if (!found) {
                    ZrCore_Value_ResetAsNull(destination);
                }
            }
            DONE(1);


#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_GET_GLOBAL:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(GET_GLOBAL) {
                // GET_GLOBAL 指令格式：
                // operandExtra (E) = destSlot (destination已通过E(instruction)定义)
                // operand1[0] (A1) = 0 (未使用)
                // operand1[1] (B1) = 0 (未使用)
                // GET_GLOBAL 用于获取全局 zr 对象到堆栈
                SZrGlobalState *global = state->global;
                if (global != ZR_NULL && global->zrObject.type == ZR_VALUE_TYPE_OBJECT) {
                    ZrCore_Value_Copy(state, destination, &global->zrObject);
                } else {
                    // 如果 zr 对象未初始化，返回 null
                    ZrCore_Value_ResetAsNull(destination);
                }
            }
            DONE(1);

            ZR_INSTRUCTION_LABEL(TYPEOF) {
                SZrTypeValue stableTargetValue;
                SZrTypeValue reflectedTypeValue;
                opA = FRAME_VALUE_SLOT(A1(instruction));
                stableTargetValue = *opA;
                ZrCore_Value_ResetAsNull(&reflectedTypeValue);
                SAVE_PC(state, callInfo);
                state->stackTop.valuePointer = callInfo->functionTop.valuePointer;
                if (!ZrCore_Reflection_TypeOfValue(state, &stableTargetValue, &reflectedTypeValue)) {
                    ZrCore_Debug_RunError(state, "TYPEOF: failed to materialize runtime type");
                }
                if (state->stackTop.valuePointer < callInfo->functionBase.valuePointer + 1 ||
                    state->stackTop.valuePointer > callInfo->functionTop.valuePointer) {
                    state->stackTop.valuePointer = callInfo->functionTop.valuePointer;
                }
                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                if (destination == &ret) {
                    *destination = reflectedTypeValue;
                } else {
                    ZrCore_Value_Copy(state, destination, &reflectedTypeValue);
                }
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_GET_MEMBER:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(GET_MEMBER) {
                SZrString *memberName = execution_resolve_function_member_symbol(currentFunction, B1(instruction));
                TZrNativeString memberNativeName;

                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (memberName == ZR_NULL) {
                    ZrCore_Debug_RunError(state, "GET_MEMBER: invalid member id");
                } else if (packedDirectValueBase != ZR_NULL && !recordHelpers &&
                           (object_try_read_array_length(state, opA, memberName, destination) ||
                            /* The global object holds the types of every file, so look in this one first. */
                            (opA->value.object == state->global->zrObject.value.object &&
                             ZrCore_Execution_TryGetDeclaredType(
                                     state, currentFunction, opA, memberName, destination)) ||
                            object_try_copy_own_member_by_interned_name(opA, memberName, destination))) {
                    /* A packed frame has no inline struct slot to read from or store to. */
                } else if (packedDirectValueBase == ZR_NULL && execution_inline_frame_try_get_member_by_name(
                                   state, currentFunction, base, A1(instruction), memberName, destination)) {
                } else if (opA->type != ZR_VALUE_TYPE_OBJECT &&
                           opA->type != ZR_VALUE_TYPE_ARRAY &&
                           opA->type != ZR_VALUE_TYPE_STRING) {
                    ZrCore_Debug_RunError(state, "GET_MEMBER: receiver must be an object, array, or string");
                } else if (!execution_member_get_by_name(state, programCounter, opA, memberName, destination)) {
                    memberNativeName = ZrCore_String_GetNativeString(memberName);
                    ZrCore_Debug_RunError(state,
                                          "GET_MEMBER: missing member '%s'",
                                          memberNativeName != ZR_NULL ? memberNativeName : "<unknown>");
                } else {
                    RELOAD_FRAME_IF_STACK_MOVED();
                    execution_store_member_result_to_inline_struct_destination_if_needed(
                            state, currentFunction, base, E(instruction), destination);
                }
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SET_MEMBER:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(SET_MEMBER) {
                SZrString *memberName = execution_resolve_function_member_symbol(currentFunction, B1(instruction));
                TZrBool isInitializationWrite = execution_function_member_entry_has_flag(
                        currentFunction,
                        B1(instruction),
                        ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE);
                SZrTypeValue materializedAssignedValue__;
                const SZrTypeValue *effectiveAssignedValue__;
                ZrCore_Value_ResetAsNull(&materializedAssignedValue__);
                opA = FRAME_VALUE_SLOT(A1(instruction));
                effectiveAssignedValue__ = execution_effective_member_store_value(
                        state, currentFunction, base, E(instruction), destination, &materializedAssignedValue__);
                if (memberName == ZR_NULL) {
                    ZrCore_Debug_RunError(state, "SET_MEMBER: invalid member id");
                } else if (isInitializationWrite &&
                           execution_inline_frame_try_initialize_member_by_name_from_slot(
                                   state,
                                   currentFunction,
                                   base,
                                   A1(instruction),
                                   memberName,
                                   E(instruction),
                                   effectiveAssignedValue__)) {
                } else if (!isInitializationWrite &&
                           execution_inline_frame_try_set_member_by_name_from_slot(
                                   state,
                                   currentFunction,
                                   base,
                                   A1(instruction),
                                   memberName,
                                   E(instruction),
                                   effectiveAssignedValue__)) {
                } else if (opA->type != ZR_VALUE_TYPE_OBJECT && opA->type != ZR_VALUE_TYPE_ARRAY) {
                    ZrCore_Debug_RunError(state, "SET_MEMBER: receiver must be a writable object member");
                } else if (isInitializationWrite) {
                    if (!ZrCore_Object_InitializeMember(state, opA, memberName, effectiveAssignedValue__)) {
                        ZrCore_Debug_RunError(state, "SET_MEMBER: immutable field initialization failed");
                    }
                } else if (!execution_member_set_by_name(state, programCounter, opA, memberName, effectiveAssignedValue__)) {
                    ZrCore_Debug_RunError(state, "SET_MEMBER: receiver must be a writable object member");
                }
                RELOAD_FRAME_IF_STACK_MOVED();
                ZrCore_Value_ResetAsNull(&materializedAssignedValue__);
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_GET_MEMBER_SLOT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_GET_MEMBER_SLOT_BODY_FAST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(GET_MEMBER_SLOT) {
                EXECUTE_GET_MEMBER_SLOT_BODY();
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SET_MEMBER_SLOT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_SET_MEMBER_SLOT_BODY_FAST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SET_MEMBER_SLOT) {
                EXECUTE_SET_MEMBER_SLOT_BODY();
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SET_MEMBER_SLOT_NULL: {
                EXECUTE_SET_MEMBER_SLOT_NULL_BODY_FAST();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SET_MEMBER_SLOT_NULL) {
                EXECUTE_SET_MEMBER_SLOT_NULL_BODY();
            }
            DONE(1);

            ZR_INSTRUCTION_LABEL(META_GET) {
                SZrString *memberName = execution_resolve_function_member_symbol(currentFunction, B1(instruction));
                TZrBool resolved = ZR_FALSE;
                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (memberName == ZR_NULL) {
                    ZrCore_Debug_RunError(state, "META_GET: invalid member id");
                } else {
                    PROTECT_E(state, callInfo, {
                        resolved = execution_meta_get_member(
                                state, opA, memberName, base, (TZrUInt32)A1(instruction), destination);
                    });
                    RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                    if (!resolved && !state->hasCurrentException) {
                        ZrCore_Debug_RunError(state, "META_GET: receiver must define property getter");
                    }
                }
            }
            DONE(1);

            ZR_INSTRUCTION_LABEL(SUPER_META_GET_CACHED) {
                TZrBool resolved = ZR_FALSE;
                opA = FRAME_VALUE_SLOT(A1(instruction));
                PROTECT_E(state, callInfo, {
                    resolved = execution_meta_get_cached_member(state,
                                                                currentFunction,
                                                                B1(instruction),
                                                                opA,
                                                                base,
                                                                (TZrUInt32)A1(instruction),
                                                                destination);
                });
                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                if (!resolved && !state->hasCurrentException) {
                    ZrCore_Debug_RunError(state, "SUPER_META_GET_CACHED: receiver must define property getter");
                }
            }
            DONE(1);

            ZR_INSTRUCTION_LABEL(META_SET) {
                SZrString *memberName = execution_resolve_function_member_symbol(currentFunction, B1(instruction));
                TZrBool isPropertyInitializer = execution_function_member_entry_has_flag(
                        currentFunction,
                        B1(instruction),
                        ZR_FUNCTION_MEMBER_ENTRY_FLAG_PROPERTY_INITIALIZER);
                TZrBool resolved = ZR_FALSE;
                opA = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opB = FRAME_VALUE_SLOT(A1(instruction));
                if (memberName == ZR_NULL) {
                    ZrCore_Debug_RunError(state, "META_SET: invalid member id");
                } else if (isPropertyInitializer) {
                    PROTECT_E(state, callInfo, {
                        resolved = ZrCore_Object_InvokePropertyInitializer(state, opA, memberName, opB);
                    });
                    if (!resolved && !state->hasCurrentException) {
                        ZrCore_Debug_RunError(state, "META_SET: receiver must define property initializer");
                    }
                } else {
                    PROTECT_E(state, callInfo, {
                        resolved = execution_meta_set_member(state,
                                                             opA,
                                                             memberName,
                                                             base,
                                                             (TZrUInt32)E(instruction),
                                                             opB);
                    });
                    if (!resolved && !state->hasCurrentException) {
                        ZrCore_Debug_RunError(state, "META_SET: receiver must define property setter");
                    }
                }
            }
            DONE(1);

            ZR_INSTRUCTION_LABEL(SUPER_META_SET_CACHED) {
                TZrBool resolved = ZR_FALSE;
                opA = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opB = FRAME_VALUE_SLOT(A1(instruction));
                PROTECT_E(state, callInfo, {
                    resolved = execution_meta_set_cached_member(state,
                                                                currentFunction,
                                                                B1(instruction),
                                                                opA,
                                                                base,
                                                                (TZrUInt32)E(instruction),
                                                                opB);
                });
                if (!resolved && !state->hasCurrentException) {
                    ZrCore_Debug_RunError(state, "SUPER_META_SET_CACHED: receiver must define property setter");
                }
            }
            DONE(1);

            ZR_INSTRUCTION_LABEL(SUPER_META_GET_STATIC_CACHED) {
                TZrBool resolved = ZR_FALSE;
                opA = FRAME_VALUE_SLOT(A1(instruction));
                PROTECT_E(state, callInfo, {
                    resolved = execution_meta_get_cached_static_member(state,
                                                                       currentFunction,
                                                                       B1(instruction),
                                                                       opA,
                                                                       base,
                                                                       (TZrUInt32)A1(instruction),
                                                                       destination);
                });
                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                if (!resolved && !state->hasCurrentException) {
                    ZrCore_Debug_RunError(state, "SUPER_META_GET_STATIC_CACHED: receiver must define static property getter");
                }
            }
            DONE(1);

            ZR_INSTRUCTION_LABEL(SUPER_META_SET_STATIC_CACHED) {
                TZrBool resolved = ZR_FALSE;
                opA = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opB = FRAME_VALUE_SLOT(A1(instruction));
                PROTECT_E(state, callInfo, {
                    resolved = execution_meta_set_cached_static_member(state,
                                                                       currentFunction,
                                                                       B1(instruction),
                                                                       opA,
                                                                       base,
                                                                       (TZrUInt32)E(instruction),
                                                                       opB);
                });
                if (!resolved && !state->hasCurrentException) {
                    ZrCore_Debug_RunError(state, "SUPER_META_SET_STATIC_CACHED: receiver must define static property setter");
                }
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_GET_BY_INDEX: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_GET_BY_INDEX_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(GET_BY_INDEX) {
                EXECUTE_GET_BY_INDEX_BODY();
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SET_BY_INDEX:
                FAST_PREPARE_DESTINATION();
#endif
            ZR_INSTRUCTION_LABEL(SET_BY_INDEX) {
                EXECUTE_SET_BY_INDEX_BODY();
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ARRAY_BIND_ITEMS: {
                EXECUTE_SUPER_ARRAY_BIND_ITEMS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_ARRAY_BIND_ITEMS) {
                EXECUTE_SUPER_ARRAY_BIND_ITEMS_BODY();
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ARRAY_GET_INT: {
                EXECUTE_SUPER_ARRAY_GET_INT_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_ARRAY_GET_INT) {
                EXECUTE_SUPER_ARRAY_GET_INT_BODY();
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ARRAY_GET_INT_ITEMS: {
                EXECUTE_SUPER_ARRAY_GET_INT_ITEMS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_ARRAY_GET_INT_ITEMS) {
                EXECUTE_SUPER_ARRAY_GET_INT_ITEMS_BODY();
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ARRAY_GET_INT_PLAIN_DEST: {
                EXECUTE_SUPER_ARRAY_GET_INT_PLAIN_DEST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_ARRAY_GET_INT_PLAIN_DEST) {
                EXECUTE_SUPER_ARRAY_GET_INT_PLAIN_DEST_BODY();
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST: {
                EXECUTE_SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST) {
                EXECUTE_SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST_BODY();
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ARRAY_SET_INT: {
                EXECUTE_SUPER_ARRAY_SET_INT_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_ARRAY_SET_INT) {
                EXECUTE_SUPER_ARRAY_SET_INT_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ARRAY_SET_INT_ITEMS: {
                EXECUTE_SUPER_ARRAY_SET_INT_ITEMS_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_ARRAY_SET_INT_ITEMS) {
                EXECUTE_SUPER_ARRAY_SET_INT_ITEMS_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ARRAY_FILL_INT4_CONST: {
                EXECUTE_SUPER_ARRAY_FILL_INT4_CONST_BODY();
            }
            DONE_FAST(1);
#endif
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ARRAY_ADD_INT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_SUPER_ARRAY_ADD_INT_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_ARRAY_ADD_INT) {
                EXECUTE_SUPER_ARRAY_ADD_INT_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ARRAY_ADD_INT4: {
                EXECUTE_SUPER_ARRAY_ADD_INT4_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_ARRAY_ADD_INT4) {
                EXECUTE_SUPER_ARRAY_ADD_INT4_BODY();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ARRAY_ADD_INT4_CONST: {
                EXECUTE_SUPER_ARRAY_ADD_INT4_CONST_BODY();
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_ARRAY_ADD_INT4_CONST) {
                EXECUTE_SUPER_ARRAY_ADD_INT4_CONST_BODY();
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SUPER_ARRAY_FILL_INT4_CONST) {
                EXECUTE_SUPER_ARRAY_FILL_INT4_CONST_BODY();
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ITER_INIT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_ITER_INIT_BODY("ITER_INIT: receiver does not satisfy iterable contract");
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ITER_INIT) {
                EXECUTE_ITER_INIT_BODY("ITER_INIT: receiver does not satisfy iterable contract");
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ITER_MOVE_NEXT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_ITER_MOVE_NEXT_BODY("ITER_MOVE_NEXT: receiver does not satisfy iterator contract", DONE_FAST);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ITER_MOVE_NEXT) {
                EXECUTE_ITER_MOVE_NEXT_BODY("ITER_MOVE_NEXT: receiver does not satisfy iterator contract", DONE);
            }
            DONE(1);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DYN_ITER_INIT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_ITER_INIT_BODY("DYN_ITER_INIT: receiver does not satisfy dynamic iterable contract");
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(DYN_ITER_INIT) {
                EXECUTE_ITER_INIT_BODY("DYN_ITER_INIT: receiver does not satisfy dynamic iterable contract");
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_DYN_ITER_MOVE_NEXT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_ITER_MOVE_NEXT_BODY(
                        "DYN_ITER_MOVE_NEXT: receiver does not satisfy dynamic iterator contract", DONE_FAST);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(DYN_ITER_MOVE_NEXT) {
                EXECUTE_ITER_MOVE_NEXT_BODY(
                        "DYN_ITER_MOVE_NEXT: receiver does not satisfy dynamic iterator contract", DONE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE: {
                FAST_PREPARE_DESTINATION();
                TZrInt16 jumpOffset = (TZrInt16)B1(instruction);
                SZrTypeValue stableReceiver;
                SZrTypeValue stableResult;
                TZrBool resolved = ZR_FALSE;

                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (ZrCore_Object_TryIterMoveNextCachedArrayFast(state, opA, destination)) {
                    if (!execution_is_truthy(state, destination)) {
                        programCounter += jumpOffset;
                        UPDATE_TRAP(callInfo);
                    }
                    DONE_SKIP(2);
                }
                stableReceiver = *opA;
                ZrCore_Value_ResetAsNull(&stableResult);
                PROTECT_E(state, callInfo, {
                    resolved = ZrCore_Object_IterMoveNext(state, &stableReceiver, &stableResult);
                });
                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                if (resolved) {
                    ZrCore_Value_Copy(state, destination, &stableResult);
                } else {
                    ZrCore_Debug_RunError(state,
                                          "SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE: receiver does not satisfy iterator "
                                          "contract");
                }

                if (!execution_is_truthy(state, destination)) {
                    programCounter += jumpOffset;
                    UPDATE_TRAP(callInfo);
                }
            }
            DONE_SKIP(2);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE) {
                TZrInt16 jumpOffset = (TZrInt16)B1(instruction);
                SZrTypeValue stableReceiver;
                SZrTypeValue stableResult;
                TZrBool resolved = ZR_FALSE;

                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (ZrCore_Object_TryIterMoveNextCachedArrayFast(state, opA, destination)) {
                    if (!execution_is_truthy(state, destination)) {
                        programCounter += jumpOffset;
                        UPDATE_TRAP(callInfo);
                    }
                    DONE_SKIP(2);
                }
                stableReceiver = *opA;
                ZrCore_Value_ResetAsNull(&stableResult);
                PROTECT_E(state, callInfo, {
                    resolved = ZrCore_Object_IterMoveNext(state, &stableReceiver, &stableResult);
                });
                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                if (resolved) {
                    ZrCore_Value_Copy(state, destination, &stableResult);
                } else {
                    ZrCore_Debug_RunError(state,
                                          "SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE: receiver does not satisfy iterator "
                                          "contract");
                }

                if (!execution_is_truthy(state, destination)) {
                    programCounter += jumpOffset;
                    UPDATE_TRAP(callInfo);
                }
            }
            DONE_SKIP(2);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE: {
                FAST_PREPARE_DESTINATION();
                TZrInt16 jumpOffset = (TZrInt16)B1(instruction);
                SZrTypeValue stableReceiver;
                SZrTypeValue stableResult;
                TZrBool resolved = ZR_FALSE;

                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (ZrCore_Object_TryIterMoveNextCachedArrayFast(state, opA, destination)) {
                    if (!execution_is_truthy(state, destination)) {
                        programCounter += jumpOffset;
                        UPDATE_TRAP(callInfo);
                    }
                    DONE_SKIP(2);
                }
                stableReceiver = *opA;
                ZrCore_Value_ResetAsNull(&stableResult);
                PROTECT_E(state, callInfo, {
                    resolved = ZrCore_Object_IterMoveNext(state, &stableReceiver, &stableResult);
                });
                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                if (resolved) {
                    ZrCore_Value_Copy(state, destination, &stableResult);
                } else {
                    ZrCore_Debug_RunError(state,
                                          "SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE: receiver does not satisfy dynamic "
                                          "iterator contract");
                }

                if (!execution_is_truthy(state, destination)) {
                    programCounter += jumpOffset;
                    UPDATE_TRAP(callInfo);
                }
            }
            DONE_SKIP(2);
#endif
            ZR_INSTRUCTION_LABEL(SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE) {
                TZrInt16 jumpOffset = (TZrInt16)B1(instruction);
                SZrTypeValue stableReceiver;
                SZrTypeValue stableResult;
                TZrBool resolved = ZR_FALSE;

                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (ZrCore_Object_TryIterMoveNextCachedArrayFast(state, opA, destination)) {
                    if (!execution_is_truthy(state, destination)) {
                        programCounter += jumpOffset;
                        UPDATE_TRAP(callInfo);
                    }
                    DONE_SKIP(2);
                }
                stableReceiver = *opA;
                ZrCore_Value_ResetAsNull(&stableResult);
                PROTECT_E(state, callInfo, {
                    resolved = ZrCore_Object_IterMoveNext(state, &stableReceiver, &stableResult);
                });
                RELOAD_DESTINATION_AFTER_PROTECT(callInfo, instruction);
                if (resolved) {
                    ZrCore_Value_Copy(state, destination, &stableResult);
                } else {
                    ZrCore_Debug_RunError(state,
                                          "SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE: receiver does not satisfy dynamic "
                                          "iterator contract");
                }

                if (!execution_is_truthy(state, destination)) {
                    programCounter += jumpOffset;
                    UPDATE_TRAP(callInfo);
                }
            }
            DONE_SKIP(2);

#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_ITER_CURRENT: {
                FAST_PREPARE_DESTINATION();
                EXECUTE_ITER_CURRENT_BODY(DONE_FAST);
            }
            DONE_FAST(1);
#endif
            ZR_INSTRUCTION_LABEL(ITER_CURRENT) {
                EXECUTE_ITER_CURRENT_BODY(DONE);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_JUMP: {
                JUMP_FAST(callInfo, instruction, 0);
#ifdef ZR_VM_HOST_JIT_DISPATCH
                if (ZR_UNLIKELY(state->global->jitDispatch && A2(instruction) < 0 && trap == ZR_DEBUG_SIGNAL_NONE))
                    goto LZrJitBackedge;
#endif
            }
            DONE_AFTER_TRAP_FAST_ONE();
#endif
            ZR_INSTRUCTION_LABEL(JUMP) {
                JUMP(callInfo, instruction, 0);
#ifdef ZR_VM_HOST_JIT_DISPATCH
                if (ZR_UNLIKELY(state->global->jitDispatch && A2(instruction) < 0 && trap == ZR_DEBUG_SIGNAL_NONE))
                    goto LZrJitBackedge;
#endif
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_JUMP_IF: {
                SZrTypeValue *condValue = FRAME_VALUE_SLOT(E(instruction));
                TZrBool condition = execution_is_truthy(state, condValue);

                if (!condition) {
                    JUMP_FAST(callInfo, instruction, 0);
                }
            }
            DONE_AFTER_TRAP_FAST_ONE();
#endif
            ZR_INSTRUCTION_LABEL(JUMP_IF) {
                // JUMP_IF 指令格式：
                // operandExtra (E) = condSlot (条件值的栈槽)
                // operand2[0] (A2) = offset (相对跳转偏移量)
                // 如果条件为假，跳转到 else 分支；如果条件为真，继续执行 then 分支
                SZrTypeValue *condValue = FRAME_VALUE_SLOT(E(instruction));
                TZrBool condition = execution_is_truthy(state, condValue);
                
                // 如果条件为假，跳转到 else 分支
                if (!condition) {
                    JUMP(callInfo, instruction, 0);
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_JUMP_IF_BOOL_FALSE: {
                EXECUTE_JUMP_IF_BOOL_FALSE_BODY(JUMP_FAST, callInfo);
            }
            DONE_AFTER_TRAP_FAST_ONE();
#endif
            ZR_INSTRUCTION_LABEL(JUMP_IF_BOOL_FALSE) {
                EXECUTE_JUMP_IF_BOOL_FALSE_BODY(JUMP, callInfo);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_JUMP_IF_GREATER_SIGNED: {
                EXECUTE_JUMP_IF_GREATER_SIGNED_BODY(JUMP1_16_FAST, callInfo);
            }
            DONE_AFTER_TRAP_FAST_ONE();
#endif
            ZR_INSTRUCTION_LABEL(JUMP_IF_GREATER_SIGNED) {
                // JUMP_IF_GREATER_SIGNED 指令格式：
                // operandExtra (E) = leftSlot
                // operand1[0] (A1) = rightSlot
                // operand1[1] (B1) = 16-bit 相对跳转偏移量
                // 如果 left > right，则跳转
                EXECUTE_JUMP_IF_GREATER_SIGNED_BODY(JUMP1_16, callInfo);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_JUMP_IF_LESS_EQUAL_SIGNED: {
                EXECUTE_JUMP_IF_LESS_EQUAL_SIGNED_BODY(JUMP1_16_FAST, callInfo);
            }
            DONE_AFTER_TRAP_FAST_ONE();
#endif
            ZR_INSTRUCTION_LABEL(JUMP_IF_LESS_EQUAL_SIGNED) {
                EXECUTE_JUMP_IF_LESS_EQUAL_SIGNED_BODY(JUMP1_16, callInfo);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_JUMP_IF_NOT_EQUAL_SIGNED: {
                EXECUTE_JUMP_IF_NOT_EQUAL_SIGNED_BODY(JUMP1_16_FAST, callInfo);
            }
            DONE_AFTER_TRAP_FAST_ONE();
#endif
            ZR_INSTRUCTION_LABEL(JUMP_IF_NOT_EQUAL_SIGNED) {
                // operandExtra (E) = leftSlot
                // operand1[0] (A1) = rightSlot
                // operand1[1] (B1) = 16-bit relative jump offset
                // Fused LOGICAL_EQUAL_SIGNED + JUMP_IF: jump when equality is false.
                EXECUTE_JUMP_IF_NOT_EQUAL_SIGNED_BODY(JUMP1_16, callInfo);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_JUMP_IF_NOT_EQUAL_SIGNED_CONST: {
                EXECUTE_JUMP_IF_NOT_EQUAL_SIGNED_CONST_BODY(JUMP1_16_FAST, callInfo);
            }
            DONE_AFTER_TRAP_FAST_ONE();
#endif
            ZR_INSTRUCTION_LABEL(JUMP_IF_NOT_EQUAL_SIGNED_CONST) {
                // operandExtra (E) = leftSlot
                // operand1[0] (A1) = signed int constant index
                // operand1[1] (B1) = 16-bit relative jump offset
                // Fused LOGICAL_EQUAL_SIGNED_CONST + JUMP_IF: jump when equality is false.
                EXECUTE_JUMP_IF_NOT_EQUAL_SIGNED_CONST_BODY(JUMP1_16, callInfo);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_JUMP_IF_GREATER_EQUAL_SIGNED_CONST: {
                EXECUTE_JUMP_IF_GREATER_EQUAL_SIGNED_CONST_BODY(JUMP1_16_FAST, callInfo);
            }
            DONE_AFTER_TRAP_FAST_ONE();
#endif
            ZR_INSTRUCTION_LABEL(JUMP_IF_GREATER_EQUAL_SIGNED_CONST) {
                // operandExtra (E) = leftSlot
                // operand1[0] (A1) = signed int constant index
                // operand1[1] (B1) = 16-bit relative jump offset
                EXECUTE_JUMP_IF_GREATER_EQUAL_SIGNED_CONST_BODY(JUMP1_16, callInfo);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_JUMP_IF_GREATER_SIGNED_CONST: {
                EXECUTE_JUMP_IF_GREATER_SIGNED_CONST_BODY(JUMP1_16_FAST, callInfo);
            }
            DONE_AFTER_TRAP_FAST_ONE();
#endif
            ZR_INSTRUCTION_LABEL(JUMP_IF_GREATER_SIGNED_CONST) {
                // operandExtra (E) = leftSlot
                // operand1[0] (A1) = signed int constant index
                // operand1[1] (B1) = 16-bit relative jump offset
                EXECUTE_JUMP_IF_GREATER_SIGNED_CONST_BODY(JUMP1_16, callInfo);
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_JUMP_IF_NULL: {
                EXECUTE_JUMP_IF_NULL_BODY(JUMP1_16_FAST, callInfo);
            }
            DONE_AFTER_TRAP_FAST_ONE();
#endif
            ZR_INSTRUCTION_LABEL(JUMP_IF_NULL) {
                EXECUTE_JUMP_IF_NULL_BODY(JUMP1_16, callInfo);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(REQUIRE_NON_NULL) {
                opA = FRAME_VALUE_SLOT(E(instruction));
                if (ZR_UNLIKELY(ZR_VALUE_IS_TYPE_NULL(opA->type))) {
                    SAVE_PC(state, callInfo);
                    execution_clear_pending_control(state);
                    if (!ZrCore_Exception_RaiseNamedRuntimeError(
                                state,
                                "NullReferenceError",
                                "Direct access through a null receiver",
                                callInfo)) {
                        if (!ZrCore_Exception_NormalizeStatus(
                                    state, ZR_THREAD_STATUS_EXCEPTION_ERROR)) {
                            ZrCore_Exception_Throw(
                                    state, ZR_THREAD_STATUS_EXCEPTION_ERROR);
                        }
                    }
                    if (execution_unwind_exception_to_handler(state, &callInfo)) {
                        goto LZrReturning;
                    }
                    ZrCore_Exception_Throw(state, state->currentExceptionStatus);
                    ZR_ABORT();
                }
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_CREATE_CLOSURE:
#endif
            ZR_INSTRUCTION_LABEL(CREATE_CLOSURE) {
                // CREATE_CLOSURE 指令格式：
                // operandExtra (E) = destSlot (destination已通过E(instruction)定义)
                // operand1[0] (A1) = functionConstantIndex
                // operand1[1] (B1) = closureVarCount
                TZrSize functionConstantIndex = A1(instruction);
                SZrTypeValue *functionConstant = CONST(functionConstantIndex);
                destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));
                // 从常量池获取函数对象
                // 注意：编译器将SZrFunction*存储为ZR_VALUE_TYPE_CLOSURE类型，但value.object实际指向SZrFunction*
                SZrFunction *function = ZR_NULL;
                if (functionConstant->type == ZR_VALUE_TYPE_CLOSURE ||
                    functionConstant->type == ZR_VALUE_TYPE_FUNCTION) {
                    // 从raw object获取实际的函数对象
                    SZrRawObject *rawObject = functionConstant->value.object;
                    if (rawObject != ZR_NULL && rawObject->type == ZR_RAW_OBJECT_TYPE_FUNCTION) {
                        function = ZR_CAST(SZrFunction *, rawObject);
                    }
                }
                if (function != ZR_NULL) {
                    SZrClosureValue **parentClosureValues =
                            closure != ZR_NULL ? closure->closureValuesExtend : ZR_NULL;
                    if (!execution_try_reuse_preinstalled_top_level_closure(state,
                                                                            closure,
                                                                            function,
                                                                            base,
                                                                            destination)) {
                        execution_push_closure_to_effective_destination_no_profile(state,
                                                                                   function,
                                                                                   parentClosureValues,
                                                                                   base,
                                                                                   BASE(E(instruction)),
                                                                                   destination);
                    }
                } else {
                    // 类型错误或函数为NULL
                    execution_prepare_destination_for_direct_store_no_profile(state, destination);
                    ZrCore_Value_ResetAsNull(destination);
                }
                EXECUTION_POLL_AFTER_ALLOCATION();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_CREATE_OBJECT:
#endif
            ZR_INSTRUCTION_LABEL(CREATE_OBJECT) {
                // 创建空对象
                SZrObject *object;
                destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));
                if (currentFunction != ZR_NULL &&
                    ZrCore_Execution_TryCreateInstance(
                            state,
                            currentFunction,
                            (TZrUInt32)(programCounter - currentFunction->instructionsList),
                            destination)) {
                    (void)ZrCore_Function_CopyObjectValueToFrameSlotInline(
                            state, currentFunction, base, E(instruction), destination);
                    EXECUTION_POLL_AFTER_ALLOCATION();
                    DONE_SKIP(2);
                }
                /* The operand is the expected number of entries, or zero. */
                object = ZrCore_Object_New(state, ZR_NULL);
                execution_prepare_destination_for_direct_store_no_profile(state, destination);
                if (object != ZR_NULL) {
                    ZrCore_Object_InitWithCapacity(state, object, (TZrUInt32)A2(instruction));
                    ZrCore_Value_InitAsRawObject(state, destination, ZR_CAST_RAW_OBJECT_AS_SUPER(object));
                } else {
                    ZrCore_Value_ResetAsNull(destination);
                }
                EXECUTION_POLL_AFTER_ALLOCATION();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_CREATE_ARRAY:
#endif
            ZR_INSTRUCTION_LABEL(CREATE_ARRAY) {
                // The operand is the initial length; zero preserves empty-array bytecode.
                SZrObject *array = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_ARRAY);
                destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? &ret : FRAME_VALUE_SLOT(E(instruction));
                execution_prepare_destination_for_direct_store_no_profile(state, destination);
                if (array != ZR_NULL) {
                    ZrCore_Object_Init(state, array);
                    ZrCore_Value_InitAsRawObject(state, destination, ZR_CAST_RAW_OBJECT_AS_SUPER(array));
                    PROTECT_E(state, callInfo, {
                        ZrCore_Object_InitializeArrayElements(state, array, (TZrUInt32)A2(instruction));
                    });
                } else {
                    ZrCore_Value_ResetAsNull(destination);
                }
                EXECUTION_POLL_AFTER_ALLOCATION();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_CREATE_INLINE_ARRAY:
#endif
            ZR_INSTRUCTION_LABEL(CREATE_INLINE_ARRAY) {
                SZrObject *array = ZrCore_Object_NewInlineArray(
                        state,
                        currentFunction,
                        (TZrUInt32)A1(instruction),
                        (TZrUInt32)B1(instruction));
                destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG
                                      ? &ret
                                      : FRAME_VALUE_SLOT(E(instruction));
                execution_prepare_destination_for_direct_store_no_profile(state, destination);
                if (array != ZR_NULL) {
                    ZrCore_Value_InitAsRawObject(
                            state,
                            destination,
                            ZR_CAST_RAW_OBJECT_AS_SUPER(array));
                } else {
                    ZrCore_Value_ResetAsNull(destination);
                    ZrCore_Debug_RunError(state, "CREATE_INLINE_ARRAY: invalid inline array layout");
                }
                EXECUTION_POLL_AFTER_ALLOCATION();
            }
            DONE(1);
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
LZrFastInstruction_BIND_INLINE_ARRAY_ELEMENT_PLACE:
#endif
            ZR_INSTRUCTION_LABEL(BIND_INLINE_ARRAY_ELEMENT_PLACE) {
                TZrInt64 elementIndex;
                opA = FRAME_VALUE_SLOT(B1(instruction));
                if (opA == ZR_NULL || !ZR_VALUE_IS_TYPE_INT(opA->type) ||
                    (ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type) &&
                     opA->value.nativeObject.nativeUInt64 > (TZrUInt64)ZR_TYPE_RANGE_INT64_MAX)) {
                    ZrCore_Debug_RunError(
                            state,
                            "BIND_INLINE_ARRAY_ELEMENT_PLACE: index must be an integer");
                } else {
                    elementIndex = ZR_VALUE_IS_TYPE_UNSIGNED_INT(opA->type)
                                           ? (TZrInt64)opA->value.nativeObject.nativeUInt64
                                           : opA->value.nativeObject.nativeInt64;
                    if (!ZrCore_Function_BindFrameSlotInlineArrayElement(
                                state,
                                currentFunction,
                                base,
                                (TZrUInt32)E(instruction),
                                (TZrUInt32)A1(instruction),
                                elementIndex)) {
                        opA = FRAME_VALUE_SLOT(A1(instruction));
                        ZrCore_Debug_RunError(
                                state,
                                opA != ZR_NULL && opA->type == ZR_VALUE_TYPE_ARRAY && opA->value.object != ZR_NULL &&
                                                ZR_CAST_OBJECT(state, opA->value.object)->inlineArrayElementByteSize != 0u
                                        ? "Array index out of range"
                                        : "BIND_INLINE_ARRAY_ELEMENT_PLACE: invalid inline array element");
                    }
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(OWN_UNIQUE) {
                TZrStackValuePointer sourceBase = BASE(A1(instruction));
                TZrStackValuePointer destinationBase =
                        E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                execution_clear_registered_owner_mirror(state, sourceBase, opA);
                execution_clear_registered_owner_mirror(state, destinationBase, destination);
                if (!ZrCore_Ownership_UniqueValue(state, destination, opA)) {
                    ZrCore_Ownership_ReleaseValue(state, destination);
                }
                execution_refresh_registered_owner_mirror(state, sourceBase, opA);
                execution_refresh_registered_owner_mirror(state, destinationBase, destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(OWN_VIEW_SHARED)
            ZR_INSTRUCTION_LABEL(OWN_BORROW) {
                TZrStackValuePointer destinationBase =
                        E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                execution_clear_registered_owner_mirror(state, destinationBase, destination);
                if (!ZrCore_Ownership_BorrowValue(state, destination, opA)) {
                    ZrCore_Value_ResetAsNull(destination);
                }
                execution_refresh_registered_owner_mirror(state, destinationBase, destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(OWN_VIEW_MUT)
            ZR_INSTRUCTION_LABEL(OWN_LOAN) {
                TZrStackValuePointer sourceBase = BASE(A1(instruction));
                TZrStackValuePointer destinationBase =
                        E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                execution_clear_registered_owner_mirror(state, sourceBase, opA);
                execution_clear_registered_owner_mirror(state, destinationBase, destination);
                if (!ZrCore_Ownership_LoanValue(state, destination, opA)) {
                    ZrCore_Value_ResetAsNull(destination);
                }
                execution_refresh_registered_owner_mirror(state, sourceBase, opA);
                execution_refresh_registered_owner_mirror(state, destinationBase, destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(OWN_SHARE) {
                TZrStackValuePointer sourceBase = BASE(A1(instruction));
                TZrStackValuePointer destinationBase =
                        E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                execution_clear_registered_owner_mirror(state, sourceBase, opA);
                execution_clear_registered_owner_mirror(state, destinationBase, destination);
                if (!ZrCore_Ownership_ShareValue(state, destination, opA)) {
                    ZrCore_Value_ResetAsNull(destination);
                }
                execution_refresh_registered_owner_mirror(state, sourceBase, opA);
                execution_refresh_registered_owner_mirror(state, destinationBase, destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(OWN_DEGRADE) {
                TZrStackValuePointer destinationBase =
                        E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                execution_clear_registered_owner_mirror(state, destinationBase, destination);
                if (!ZrCore_Ownership_DegradeValue(state, destination, opA)) {
                    ZrCore_Value_ResetAsNull(destination);
                }
                execution_refresh_registered_owner_mirror(state, destinationBase, destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(OWN_DETACH) {
                TZrStackValuePointer sourceBase = BASE(A1(instruction));
                TZrStackValuePointer destinationBase =
                        E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                execution_clear_registered_owner_mirror(state, sourceBase, opA);
                execution_clear_registered_owner_mirror(state, destinationBase, destination);
                if (!ZrCore_Ownership_IntoGcBoxValue(state, destination, opA) &&
                    !ZrCore_Ownership_DetachValue(state, destination, opA)) {
                    ZrCore_Value_ResetAsNull(destination);
                }
                execution_refresh_registered_owner_mirror(state, sourceBase, opA);
                execution_refresh_registered_owner_mirror(state, destinationBase, destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(OWN_INTO_GC_BOX) {
                TZrStackValuePointer sourceBase = BASE(A1(instruction));
                TZrStackValuePointer destinationBase =
                        E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                execution_clear_registered_owner_mirror(state, sourceBase, opA);
                execution_clear_registered_owner_mirror(state, destinationBase, destination);
                if (!ZrCore_Ownership_IntoGcBoxValue(state, destination, opA)) {
                    ZrCore_Value_ResetAsNull(destination);
                }
                execution_refresh_registered_owner_mirror(state, sourceBase, opA);
                execution_refresh_registered_owner_mirror(state, destinationBase, destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(OWN_RETURN_TO_GC) {
                TZrStackValuePointer sourceBase = BASE(A1(instruction));
                TZrStackValuePointer destinationBase =
                        E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                execution_clear_registered_owner_mirror(state, sourceBase, opA);
                execution_clear_registered_owner_mirror(state, destinationBase, destination);
                if (!ZrCore_Ownership_DetachValue(state, destination, opA)) {
                    ZrCore_Value_ResetAsNull(destination);
                }
                execution_refresh_registered_owner_mirror(state, sourceBase, opA);
                execution_refresh_registered_owner_mirror(state, destinationBase, destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(PROPERTY_REF_CREATE_MEMBER) {
                destination = FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                if (!ZrCore_PropertyReference_CreateMember(
                            state,
                            currentFunction,
                            base,
                            (TZrUInt32)A1(instruction),
                            opA,
                            (TZrUInt32)B1(instruction),
                            destination)) {
                    ZrCore_Debug_RunError(
                            state,
                            "PROPERTY_REF_CREATE_MEMBER: invalid bound Place");
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(PROPERTY_REF_CREATE_INDEX) {
                destination = FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                opB = FRAME_VALUE_SLOT(B1(instruction));
                if (!ZrCore_PropertyReference_CreateIndex(
                            state, opA, opB, destination)) {
                    ZrCore_Debug_RunError(
                            state,
                            "PROPERTY_REF_CREATE_INDEX: invalid indexed Place");
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(PROPERTY_REF_CREATE_LOCAL) {
                destination = FRAME_VALUE_SLOT(E(instruction));
                if (!ZrCore_PropertyReference_CreateFrameSlot(
                            state,
                            currentFunction,
                            base,
                            (TZrUInt32)A2(instruction),
                            destination)) {
                    ZrCore_Debug_RunError(
                            state,
                            "PROPERTY_REF_CREATE_LOCAL: invalid local Place");
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(PROPERTY_REF_LOAD) {
                PROTECT_E(state, callInfo, {
                    if (!ZrCore_PropertyReference_Load(state,
                                                      FRAME_VALUE_SLOT(A2(instruction)),
                                                      FRAME_VALUE_SLOT(E(instruction)))) {
                        ZrCore_Debug_RunError(
                                state, "PROPERTY_REF_LOAD: invalid managed property reference");
                    }
                });
                destination = FRAME_VALUE_SLOT(E(instruction));
                execution_store_member_result_to_inline_struct_destination_if_needed(
                        state, currentFunction, base, E(instruction), destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(PROPERTY_REF_STORE) {
                PROTECT_E(state, callInfo, {
                    SZrTypeValue materializedValue;
                    const SZrTypeValue *source = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG
                                                        ? &ret : FRAME_VALUE_SLOT(E(instruction));
                    TZrSize rootDepth = state->temporaryRootLength;
                    if (E(instruction) != ZR_INSTRUCTION_USE_RET_FLAG) {
                        source = execution_effective_member_store_value(
                                state, currentFunction, base, E(instruction), source, &materializedValue);
                    }
                    if (source == &materializedValue &&
                        !ZrCore_Gc_TemporaryRootPush(state, materializedValue.value.object)) {
                        ZrCore_Debug_RunError(state, "PROPERTY_REF_STORE: failed to root inline value");
                    }
                    UPDATE_BASE(callInfo);
                    TZrBool stored = ZrCore_PropertyReference_Store(
                            state, FRAME_VALUE_SLOT(A1(instruction)), source);
                    ZrCore_Gc_TemporaryRootsRestore(state, rootDepth);
                    if (!stored) {
                        ZrCore_Debug_RunError(
                                state, "PROPERTY_REF_STORE: invalid managed property reference");
                    }
                });
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(OWN_WAKE) {
                TZrStackValuePointer destinationBase =
                        E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                execution_clear_registered_owner_mirror(state, destinationBase, destination);
                if (!ZrCore_Ownership_WakeValue(state, destination, opA)) {
                    ZrCore_Value_ResetAsNull(destination);
                }
                execution_refresh_registered_owner_mirror(state, destinationBase, destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(OWN_DROP) {
                TZrStackValuePointer sourceBase = BASE(A1(instruction));
                TZrStackValuePointer destinationBase =
                        E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                execution_clear_registered_owner_mirror(state, sourceBase, opA);
                execution_clear_registered_owner_mirror(state, destinationBase, destination);
                SAVE_STATE(state, callInfo);
                ZrCore_Ownership_ReleaseValue(state, opA);
                /* A destructor can grow the stack. No operand pointer from
                 * before the release may be used after that call. */
                UPDATE_BASE(callInfo);
                destination = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG
                                      ? &ret : FRAME_VALUE_SLOT(E(instruction));
                execution_prepare_destination_for_direct_store_no_profile(state, destination);
                UPDATE_BASE(callInfo);
                sourceBase = BASE(A1(instruction));
                destinationBase = E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG
                                          ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                ZrCore_Value_ResetAsNull(destination);
                execution_refresh_registered_owner_mirror(state, sourceBase, opA);
                execution_refresh_registered_owner_mirror(state, destinationBase, destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(OWN_RETURN_LOAN) {
                TZrStackValuePointer sourceBase = BASE(A1(instruction));
                TZrStackValuePointer destinationBase =
                        E(instruction) == ZR_INSTRUCTION_USE_RET_FLAG ? ZR_NULL : BASE(E(instruction));
                destination = destinationBase == ZR_NULL ? &ret : FRAME_VALUE_SLOT(E(instruction));
                opA = FRAME_VALUE_SLOT(A1(instruction));
                execution_clear_registered_owner_mirror(state, sourceBase, opA);
                execution_clear_registered_owner_mirror(state, destinationBase, destination);
                if (!ZrCore_Ownership_ReturnLoanValue(state, destination, opA)) {
                    ZrCore_Value_ResetAsNull(destination);
                }
                execution_refresh_registered_owner_mirror(state, sourceBase, opA);
                execution_refresh_registered_owner_mirror(state, destinationBase, destination);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(MARK_TO_BE_CLOSED) {
                TZrSize closeSlot = E(instruction);
                TZrStackValuePointer closePointer = BASE(closeSlot);
                SZrTypeValue *closeValue = FRAME_VALUE_SLOT(closeSlot);
                if (closeValue != ZR_NULL && closeValue != &closePointer->value) {
                    execution_copy_stack_value_allowing_overlap_no_profile(state, &closePointer->value, closeValue);
                }
                ZrCore_Closure_ToBeClosedValueClosureNew(state, closePointer);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(MARK_CLOSE_PROXY) {
                SAVE_STATE(state, callInfo);
                if (!ZrCore_Closure_MarkCloseProxy(
                            state, BASE(E(instruction)), BASE(A1(instruction)))) {
                    ZrCore_Debug_RunError(state, "MARK_CLOSE_PROXY: invalid registration");
                }
                UPDATE_BASE(callInfo);
                UPDATE_TRAP(callInfo);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(CLOSE_SCOPE) {
                callInfo->context.context.programCounter = programCounter + 1;
                close_scope_cleanup_registrations(state, E(instruction));
                RESUME_AFTER_NATIVE_CALL(state, callInfo);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(TRY) {
                if (!execution_push_exception_handler(state, callInfo, E(instruction))) {
                    if (!ZrCore_Exception_NormalizeStatus(state, ZR_THREAD_STATUS_MEMORY_ERROR)) {
                        ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_MEMORY_ERROR);
                    }
                    ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_MEMORY_ERROR);
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(END_TRY) {
                SZrVmExceptionHandlerState *handlerState = execution_find_handler_state(state, callInfo, E(instruction));
                SZrFunction *handlerFunction = ZR_NULL;
                const SZrFunctionExceptionHandlerInfo *handlerInfo =
                        execution_lookup_exception_handler_info(state, handlerState, &handlerFunction);

                if (handlerState != ZR_NULL) {
                    if (handlerInfo != ZR_NULL && handlerInfo->hasFinally) {
                        execution_enter_finally(state, handlerState);
                    } else {
                        execution_pop_exception_handler(state, handlerState);
                    }
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(THROW) {
                SZrTypeValue payload;

                SAVE_PC(state, callInfo);
                payload = *FRAME_VALUE_SLOT(E(instruction));
                if (!ZrCore_Exception_NormalizeThrownValue(state,
                                                          &payload,
                                                          callInfo,
                                                          ZR_THREAD_STATUS_RUNTIME_ERROR)) {
                    if (!ZrCore_Exception_NormalizeStatus(state, ZR_THREAD_STATUS_EXCEPTION_ERROR)) {
                        ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_EXCEPTION_ERROR);
                    }
                    ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_EXCEPTION_ERROR);
                }

                execution_clear_pending_control(state);
                if (execution_unwind_exception_to_handler(state, &callInfo)) {
                    goto LZrReturning;
                }

                ZrCore_Exception_Throw(state, state->currentExceptionStatus);
                ZR_ABORT();
            }
            ZR_INSTRUCTION_LABEL(CATCH) {
                if (state->hasCurrentException) {
                    ZrCore_Value_Copy(state, destination, &state->currentException);
                    ZrCore_Exception_ClearCurrent(state);
                } else {
                    ZrCore_Value_ResetAsNull(destination);
                }
                execution_clear_pending_control(state);
                RESUME_AFTER_NATIVE_CALL(state, callInfo);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(END_FINALLY) {
                SZrVmExceptionHandlerState *handlerState = execution_find_handler_state(state, callInfo, E(instruction));
                SZrCallInfo *resumeCallInfo;
                TZrStackValuePointer targetSlot;

                if (handlerState != ZR_NULL) {
                    execution_finish_finally(state, handlerState);
                    RESUME_AFTER_NATIVE_CALL(state, callInfo);
                }

                switch (state->pendingControl.kind) {
                    case ZR_VM_PENDING_CONTROL_NONE:
                        break;
                    case ZR_VM_PENDING_CONTROL_EXCEPTION:
                        resumeCallInfo = state->pendingControl.callInfo != ZR_NULL
                                                 ? state->pendingControl.callInfo
                                                 : callInfo;
                        callInfo = resumeCallInfo;
                        if (execution_unwind_exception_to_handler(state, &callInfo)) {
                            goto LZrReturning;
                        }
                        ZrCore_Exception_Throw(state, state->currentExceptionStatus);
                        break;
                    case ZR_VM_PENDING_CONTROL_RETURN:
                    case ZR_VM_PENDING_CONTROL_BREAK:
                    case ZR_VM_PENDING_CONTROL_CONTINUE:
                        resumeCallInfo = state->pendingControl.callInfo != ZR_NULL
                                                 ? state->pendingControl.callInfo
                                                 : callInfo;
                        callInfo = resumeCallInfo;
                        if (execution_resume_pending_via_outer_finally(state, &callInfo)) {
                            goto LZrReturning;
                        }

                        if (state->pendingControl.kind == ZR_VM_PENDING_CONTROL_RETURN &&
                            state->pendingControl.hasValue &&
                            resumeCallInfo != ZR_NULL &&
                            resumeCallInfo->functionBase.valuePointer != ZR_NULL) {
                            targetSlot = resumeCallInfo->functionBase.valuePointer + 1 + state->pendingControl.valueSlot;
                            ZrCore_Value_Copy(state, &targetSlot->value, &state->pendingControl.value);
                        }

                        if (execution_jump_to_instruction_offset(state,
                                                                 &callInfo,
                                                                 resumeCallInfo,
                                                                 state->pendingControl.targetInstructionOffset)) {
                            execution_clear_pending_control(state);
                            goto LZrReturning;
                        }

                        execution_clear_pending_control(state);
                        if (!ZrCore_Exception_NormalizeStatus(state, ZR_THREAD_STATUS_EXCEPTION_ERROR)) {
                            ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_EXCEPTION_ERROR);
                        }
                        ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_EXCEPTION_ERROR);
                        break;
                    default:
                        execution_clear_pending_control(state);
                        RESUME_AFTER_NATIVE_CALL(state, callInfo);
                        break;
                }
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SET_PENDING_RETURN) {
                execution_set_pending_control(state,
                                              ZR_VM_PENDING_CONTROL_RETURN,
                                              callInfo,
                                              (TZrMemoryOffset)A2(instruction),
                                              E(instruction),
                                              FRAME_VALUE_SLOT(E(instruction)));
                if (execution_resume_pending_via_outer_finally(state, &callInfo)) {
                    goto LZrReturning;
                }
                if (execution_jump_to_instruction_offset(state,
                                                         &callInfo,
                                                         callInfo,
                                                         state->pendingControl.targetInstructionOffset)) {
                    execution_clear_pending_control(state);
                    goto LZrReturning;
                }
                execution_clear_pending_control(state);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SET_PENDING_BREAK) {
                execution_set_pending_control(state,
                                              ZR_VM_PENDING_CONTROL_BREAK,
                                              callInfo,
                                              (TZrMemoryOffset)A2(instruction),
                                              0,
                                              ZR_NULL);
                if (execution_resume_pending_via_outer_finally(state, &callInfo)) {
                    goto LZrReturning;
                }
                if (execution_jump_to_instruction_offset(state,
                                                         &callInfo,
                                                         callInfo,
                                                         state->pendingControl.targetInstructionOffset)) {
                    execution_clear_pending_control(state);
                    goto LZrReturning;
                }
                execution_clear_pending_control(state);
            }
            DONE(1);
            ZR_INSTRUCTION_LABEL(SET_PENDING_CONTINUE) {
                execution_set_pending_control(state,
                                              ZR_VM_PENDING_CONTROL_CONTINUE,
                                              callInfo,
                                              (TZrMemoryOffset)A2(instruction),
                                              0,
                                              ZR_NULL);
                if (execution_resume_pending_via_outer_finally(state, &callInfo)) {
                    goto LZrReturning;
                }
                if (execution_jump_to_instruction_offset(state,
                                                         &callInfo,
                                                         callInfo,
                                                         state->pendingControl.targetInstructionOffset)) {
                    execution_clear_pending_control(state);
                    goto LZrReturning;
                }
                execution_clear_pending_control(state);
            }
            DONE(1);
#if !defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) || !ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
            ZR_INSTRUCTION_DEFAULT()
#endif
            {
                // todo: error unreachable
                char message[ZR_RUNTIME_DIAGNOSTIC_BUFFER_LENGTH];
                sprintf(message, "Not implemented op code:%d at offset %d\n", instruction.instruction.operationCode,
                        (int) (instructionsEnd - programCounter));
                ZrCore_Debug_RunError(state, message);
            }
            DONE(1);
        }
    }

LZrExecutionDone:
    execution_admission_suspend(&admission);
#ifdef ZR_VM_HOST_JIT_DISPATCH
    if (state->global->jitAccount) state->global->jitAccount(state->global->jitRuntime, admission.interpreted);
#endif
    state->executionAdmission = admission.previous;
    ZrCore_GcDomain_MutatorLeave(state);

#undef DONE
#undef DONE_FAST
#undef FETCH_PREPARE_OR_BREAK
#undef FETCH_PREPARE_FAST_ONLY
#undef FETCH_PREPARE_SHARED
#undef FETCH_DEBUG_BASE_SYNC
#undef EXECUTION_POLL_AFTER_ALLOCATION
#undef EXECUTION_MUTATOR_POLL_BEFORE_FETCH
#undef FAST_PREPARE_DESTINATION_FROM_OFFSET
#undef FAST_PREPARE_DESTINATION
#undef PREPARE_SHARED_DESTINATION
#if defined(ZR_INSTRUCTION_USE_DISPATCH_TABLE) && ZR_INSTRUCTION_DISPATCH_TABLE_SUPPORTED
#undef DONE_AFTER_TRAP_FAST_ONE
#undef FETCH_PREPARE_OR_GOTO_DONE
#undef ZR_FAST_INSTRUCTION_DISPATCH
#endif
#undef EXECUTE_GET_STACK_BODY
#undef EXECUTE_GET_STACK_BODY_FAST
#undef EXECUTE_SET_STACK_BODY
#undef EXECUTE_SET_STACK_BODY_FAST
#undef EXECUTE_GET_CONSTANT_BODY
#undef EXECUTE_GET_CONSTANT_BODY_FAST
#undef EXECUTE_RESET_STACK_NULL_BODY
#undef EXECUTE_RESET_STACK_NULL2_BODY
#undef EXECUTE_GET_MEMBER_SLOT_BODY
#undef EXECUTE_GET_MEMBER_SLOT_BODY_FAST
#undef EXECUTE_SET_MEMBER_SLOT_BODY
#undef EXECUTE_SET_MEMBER_SLOT_BODY_FAST
#undef EXECUTE_SET_MEMBER_SLOT_NULL_BODY
#undef EXECUTE_SET_MEMBER_SLOT_NULL_BODY_FAST
#undef EXECUTE_GET_BY_INDEX_BODY
#undef EXECUTE_SET_BY_INDEX_BODY
#undef EXECUTE_ITER_INIT_BODY
#undef EXECUTE_ITER_MOVE_NEXT_BODY
#undef EXECUTE_ITER_CURRENT_BODY
#undef EXECUTE_KNOWN_VM_MEMBER_CALL_BODY
#undef EXECUTE_KNOWN_VM_MEMBER_CALL_LOAD1_U8_BODY
#undef EXECUTE_KNOWN_VM_CALL_BODY
#undef EXECUTE_KNOWN_NATIVE_CALL_BODY
#undef EXECUTE_KNOWN_NATIVE_MEMBER_CALL_BODY
#undef EXECUTE_KNOWN_NATIVE_MEMBER_CALL_RECV_U8_BODY
#undef EXECUTE_SUPER_FUNCTION_CALL_NO_ARGS_BODY
#undef EXECUTE_SUPER_KNOWN_VM_CALL_NO_ARGS_BODY
#undef EXECUTE_SUPER_KNOWN_NATIVE_CALL_NO_ARGS_BODY
#undef EXECUTE_FUNCTION_CALL_BODY
#undef EXECUTE_FUNCTION_CALL_SPREAD_BODY
#undef EXECUTE_SUPER_DYN_CALL_NO_ARGS_BODY
#undef EXECUTE_SUPER_DYN_CALL_CACHED_BODY
#undef EXECUTE_DYN_CALL_BODY
#undef EXECUTE_SUPER_META_CALL_NO_ARGS_BODY
#undef EXECUTE_SUPER_META_CALL_CACHED_BODY
#undef EXECUTE_META_CALL_BODY
#undef EXECUTE_FUNCTION_TAIL_CALL_BODY
#undef EXECUTE_KNOWN_VM_TAIL_CALL_BODY
#undef EXECUTE_KNOWN_NATIVE_TAIL_CALL_BODY
#undef EXECUTE_SUPER_FUNCTION_TAIL_CALL_NO_ARGS_BODY
#undef EXECUTE_SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS_BODY
#undef EXECUTE_SUPER_KNOWN_NATIVE_TAIL_CALL_NO_ARGS_BODY
#undef EXECUTE_SUPER_DYN_TAIL_CALL_NO_ARGS_BODY
#undef EXECUTE_SUPER_DYN_TAIL_CALL_CACHED_BODY
#undef EXECUTE_DYN_TAIL_CALL_BODY
#undef EXECUTE_SUPER_META_TAIL_CALL_NO_ARGS_BODY
#undef EXECUTE_SUPER_META_TAIL_CALL_CACHED_BODY
#undef EXECUTE_META_TAIL_CALL_BODY
#undef EXECUTE_FUNCTION_RETURN_BODY
#undef EXECUTE_MATERIALIZE_CONSTANT_SLOT
#undef EXECUTE_MATERIALIZE_STACK_SLOT
#undef EXECUTE_ADD_INT_BODY
#undef EXECUTE_ADD_INT_BODY_PLAIN_DEST
#undef EXECUTE_ADD_INT_CONST_BODY
#undef EXECUTE_ADD_INT_CONST_BODY_PLAIN_DEST
#undef EXECUTE_TYPED_SIGNED_BINARY_BODY
#undef EXECUTE_TYPED_SIGNED_BINARY_BODY_PLAIN_DEST
#undef EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY
#undef EXECUTE_TYPED_SIGNED_CONST_BINARY_BODY_PLAIN_DEST
#undef EXECUTE_TYPED_NEG_SIGNED_BODY
#undef EXECUTE_TYPED_NEG_FLOAT_BODY
#undef EXECUTE_TYPED_TO_FLOAT_SIGNED_BODY
#undef EXECUTE_TYPED_TO_FLOAT_UNSIGNED_BODY
#undef EXECUTE_TYPED_TO_INT_FLOAT_BODY
#undef EXECUTE_TYPED_TO_INT_UNSIGNED_BODY
#undef EXECUTE_TYPED_TO_UINT_FLOAT_BODY
#undef EXECUTE_TYPED_TO_UINT_SIGNED_BODY
#undef EXECUTE_ADD_SIGNED_LOAD_CONST_BODY
#undef EXECUTE_ADD_SIGNED_LOAD_STACK_CONST_BODY
#undef EXECUTE_ADD_SIGNED_LOAD_STACK_BODY
#undef EXECUTE_ADD_SIGNED_MOD_CONST_BODY
#undef EXECUTE_ADD_SIGNED_LOAD_STACK_LOAD_CONST_BODY
#undef EXECUTE_SUB_SIGNED_LOAD_CONST_BODY
#undef EXECUTE_SUB_SIGNED_LOAD_STACK_CONST_BODY
#undef EXECUTE_TYPED_UNSIGNED_BINARY_BODY
#undef EXECUTE_TYPED_UNSIGNED_BINARY_BODY_PLAIN_DEST
#undef EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY
#undef EXECUTE_TYPED_UNSIGNED_CONST_BINARY_BODY_PLAIN_DEST
#undef EXECUTE_TYPED_EQUALITY_BOOL_BODY
#undef EXECUTE_TYPED_LOGICAL_NOT_BOOL_BODY
#undef EXECUTE_TYPED_EQUALITY_SIGNED_BODY
#undef EXECUTE_TYPED_EQUALITY_SIGNED_CONST_BODY
#undef EXECUTE_TYPED_EQUALITY_UNSIGNED_BODY
#undef EXECUTE_TYPED_EQUALITY_FLOAT_BODY
#undef EXECUTE_TYPED_EQUALITY_STRING_BODY
#undef EXECUTE_SUB_INT_BODY
#undef EXECUTE_SUB_INT_BODY_PLAIN_DEST
#undef EXECUTE_SUB_INT_CONST_BODY
#undef EXECUTE_SUB_INT_CONST_BODY_PLAIN_DEST
#undef EXECUTION_CHECKED_MUL_RESULT
#undef EXECUTION_CHECKED_MUL_STORE
#undef EXECUTION_CHECKED_MUL_STORE_DIRECT
#undef EXECUTE_MUL_SIGNED_BODY
#undef EXECUTE_MUL_SIGNED_BODY_PLAIN_DEST
#undef EXECUTE_MUL_SIGNED_CONST_BODY
#undef EXECUTE_MUL_SIGNED_CONST_BODY_PLAIN_DEST
#undef EXECUTE_MUL_SIGNED_LOAD_CONST_BODY
#undef EXECUTE_MUL_SIGNED_LOAD_STACK_CONST_BODY
#undef EXECUTE_MUL_SIGNED_LOAD_STACK_BODY
#undef EXECUTE_MUL_UNSIGNED_CONST_BODY
#undef EXECUTE_MUL_UNSIGNED_CONST_BODY_PLAIN_DEST
#undef EXECUTION_CHECKED_DIV_RESULT
#undef EXECUTION_CHECKED_DIV_STORE
#undef EXECUTION_CHECKED_DIV_STORE_DIRECT
#undef CHECK_ADD
#undef CHECK_SUB
#undef EXECUTE_DIV_SIGNED_BODY
#undef EXECUTE_DIV_SIGNED_CONST_BODY
#undef EXECUTE_DIV_SIGNED_CONST_BODY_PLAIN_DEST
#undef EXECUTE_DIV_SIGNED_LOAD_CONST_BODY
#undef EXECUTE_DIV_SIGNED_LOAD_STACK_CONST_BODY
#undef EXECUTE_DIV_UNSIGNED_CONST_BODY
#undef EXECUTE_DIV_UNSIGNED_CONST_BODY_PLAIN_DEST
#undef EXECUTE_MOD_SIGNED_CONST_BODY
#undef EXECUTE_MOD_SIGNED_CONST_BODY_PLAIN_DEST
#undef EXECUTE_MOD_SIGNED_LOAD_CONST_BODY
#undef EXECUTE_MOD_SIGNED_LOAD_STACK_CONST_BODY
#undef EXECUTE_MOD_UNSIGNED_CONST_BODY
#undef EXECUTE_MOD_UNSIGNED_CONST_BODY_PLAIN_DEST
#undef EXECUTE_LOGICAL_LESS_EQUAL_SIGNED_BODY
#undef EXECUTE_JUMP_IF_GREATER_SIGNED_BODY
#undef EXECUTE_JUMP_IF_LESS_EQUAL_SIGNED_BODY
#undef EXECUTE_JUMP_IF_NOT_EQUAL_SIGNED_BODY
#undef EXECUTE_JUMP_IF_GREATER_EQUAL_SIGNED_CONST_BODY
#undef EXECUTE_JUMP_IF_GREATER_SIGNED_CONST_BODY
#undef EXECUTE_JUMP_IF_NOT_EQUAL_SIGNED_CONST_BODY
#undef EXECUTE_JUMP_IF_NULL_BODY
#undef EXECUTE_JUMP_IF_BOOL_FALSE_BODY
#undef EXECUTE_SUPER_ARRAY_BIND_ITEMS_BODY
#undef EXECUTE_SUPER_ARRAY_GET_INT_BODY
#undef EXECUTE_SUPER_ARRAY_GET_INT_ITEMS_BODY
#undef EXECUTE_SUPER_ARRAY_GET_INT_PLAIN_DEST_BODY
#undef EXECUTE_SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST_BODY
#undef EXECUTE_SUPER_ARRAY_SET_INT_BODY
#undef EXECUTE_SUPER_ARRAY_SET_INT_ITEMS_BODY
#undef EXECUTE_SUPER_ARRAY_ADD_INT_BODY
#undef EXECUTE_SUPER_ARRAY_ADD_INT4_BODY
#undef EXECUTE_SUPER_ARRAY_ADD_INT4_CONST_BODY
#undef EXECUTE_SUPER_ARRAY_FILL_INT4_CONST_BODY
#undef ZrCore_Function_PreCall
#undef ZrCore_Stack_GetValue
#undef ZrCore_Value_Copy
#undef ZrCore_Debug_RunError
#undef EXECUTION_REQUIRE_OPERANDS
#undef OPERATOR_FAILED
#undef REQUIRE_DYNAMIC_CALLABLE
}
