/* Included after the member cache helpers. These borrows expire at native exit.
 * No allocation, throwing, polling or ownership transfer inside a native call. */
typedef struct SZrJitFrame {
    SZrState *state;
    SZrFunction *function;
    TZrStackValuePointer base;
    SZrTypeValue **slots;
    TZrUInt32 region;
    SZrJitExecutionContext *ctx;
} SZrJitFrame;

static TZrUInt32 execution_jit_field(TZrPtr opaque, TZrUInt32 pc, TZrInt64 *integer) {
    SZrJitFrame *frame = (SZrJitFrame *)opaque;
    SZrFunction *f = frame->function;
    SZrState *state = frame->state;
    if (pc >= f->instructionsLength) return 0;
    const TZrInstruction word = f->instructionsList[pc];
    TZrBool store = word.instruction.operationCode == ZR_INSTRUCTION_ENUM(SET_MEMBER_SLOT);
    TZrUInt32 index = word.instruction.operand.operand1[0];
    if (index >= f->stackSize || (f->frameSlotLayoutLength && !ZrCore_Function_IsDirectFrameValueSlot(f, index))) return 0;
    SZrTypeValue *receiver = execution_frame_value_slot_dispatch_fast_inline(state, f, frame->base, index, NULL, ZR_FALSE);
    if (!receiver || receiver->type != ZR_VALUE_TYPE_OBJECT || receiver->ownershipKind || !receiver->value.object) return 0;
    SZrFunctionCallSiteCacheEntry *entry = execution_member_try_get_single_slot_cache_entry_dispatch_fast(
        f, word.instruction.operand.operand1[1], store ? ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_SET : ZR_FUNCTION_CALLSITE_CACHE_KIND_MEMBER_GET);
    if (!entry || (store && execution_function_member_entry_has_flag(f, entry->memberEntryIndex,
            ZR_FUNCTION_MEMBER_ENTRY_FLAG_INITIALIZATION_WRITE))) return 0;
    SZrFunctionCallSitePicSlot *slot = &entry->picSlots[0];
    SZrObject *object = (SZrObject *)receiver->value.object;
    if (slot->cachedAccessKind != ZR_FUNCTION_CALLSITE_PIC_ACCESS_KIND_INSTANCE_FIELD ||
        !execution_member_dispatch_cached_slot_versions_match(slot) || object->prototype != slot->cachedReceiverPrototype) return 0;
    frame->ctx->receiverShape = object->prototype->shapeId;
    if (frame->ctx->expectedShape && frame->ctx->receiverShape != frame->ctx->expectedShape) return 0;
    SZrString *name = execution_member_dispatch_refresh_forwarded_cached_member_name(slot);
    if (!name) return 0;
    SZrHashKeyValuePair *pair = object_get_own_string_pair_by_name_cached_unchecked(state, object, name);
    if (!pair || pair->value.type != ZR_VALUE_TYPE_INT64 || pair->value.ownershipKind || pair->value.isGarbageCollectable) return 0;
    if (store) {
        SZrTypeValue value = pair->value;
        value.value.nativeObject.nativeInt64 = *integer;
        if (!object_try_set_existing_pair_plain_value_fast_unchecked(state, object, pair, &value)) return 0;
    } else *integer = pair->value.value.nativeObject.nativeInt64;
    ++entry->runtimeHitCount;
    return 1;
}

typedef struct SZrJitLoopCounter {
    const TZrInstruction *words;
    TZrUInt32 header, count;
} SZrJitLoopCounter;

static TZrBool execution_jit_known_call(TZrInstruction word) {
    switch (word.instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8): return ZR_TRUE;
        default: return ZR_FALSE;
    }
}

static TZrUInt32 execution_jit_low_bit(TZrUInt64 mask) {
#if defined(__GNUC__) || defined(__clang__)
    return (TZrUInt32)__builtin_ctzll(mask);
#else
    TZrUInt32 i = 0;
    while (!(mask & ((TZrUInt64)1 << i))) ++i;
    return i;
#endif
}

static TZrBool execution_jit_literals(TZrPtr opaqueFrame, TZrUInt64 mask, const TZrInt64 *expected,
                                      TZrInt64 *destination, TZrUInt64 *opaque) {
    SZrJitFrame *frame = (SZrJitFrame *)opaqueFrame;
    while (mask) {
        TZrUInt32 i = execution_jit_low_bit(mask);
        mask &= mask - 1;
        const SZrTypeValue *v = &frame->function->constantValueList[i];
        if (v->type != ZR_VALUE_TYPE_INT64 || v->ownershipKind || v->isGarbageCollectable) {
            if (!destination || (!frame->region && v->type != ZR_VALUE_TYPE_NULL)) return ZR_FALSE;
            *opaque |= (TZrUInt64)1 << i;
            destination[i] = 0;
        } else if (destination) destination[i] = v->value.nativeObject.nativeInt64;
        else if (expected[i] != v->value.nativeObject.nativeInt64) return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrBool execution_jit_prepare(SZrJitExecutionContext *ctx, TZrUInt64 mask) {
    SZrJitFrame *frame = (SZrJitFrame *)ctx->frame;
    SZrFunction *f = frame->function;
    while (mask) {
        TZrUInt32 i = execution_jit_low_bit(mask);
        mask &= mask - 1;
        if (i >= f->stackSize) return ZR_FALSE;
        if (f->frameSlotLayoutLength && !ZrCore_Function_IsDirectFrameValueSlot(f, i)) {
            if (!frame->region) return ZR_FALSE;
            continue;
        }
        SZrTypeValue *v = frame->slots[i] = execution_frame_value_slot_dispatch_fast_inline(frame->state, f, frame->base, i, NULL, ZR_FALSE);
        if (!v || v->ownershipKind || v->isGarbageCollectable) {
            if (!frame->region) return ZR_FALSE;
            continue;
        }
        ctx->writable |= (TZrUInt64)1 << i;
        if (v->type == ZR_VALUE_TYPE_INT64) {
            ctx->integers |= (TZrUInt64)1 << i;
            ctx->slots[i] = v->value.nativeObject.nativeInt64;
        } else if (!frame->region && i < f->parameterCount) return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrBool execution_try_jit(SZrState *state, SZrFunction *f, TZrStackValuePointer base,
                                 TZrUInt32 fuel, TZrUInt32 pc, TZrUInt32 region, EZrJitEntryKind kind,
                                 SZrJitExitState *exitState) {
    if (!fuel || !f->instructionsVerified || !f->stackSize || pc >= f->instructionsLength ||
        f->parameterCount > f->stackSize || f->hasVariableArguments || f->closureValueLength ||
        f->exceptionHandlerCount || f->catchClauseCount || !f->instructionsLength ||
        f->instructionsLength > ZR_JIT_MAX_WORDS || state->executionBudget || state->debugHookSignal ||
        state->debugTraceObserver || state->global->profileRuntime || state->sourceTaskFrame) return ZR_FALSE;
    SZrJitExecutionContext ctx = {0};
    SZrTypeValue *slots[ZR_JIT_MAX_SLOTS];
    TZrUInt32 count = f->constantValueLength < ZR_JIT_MAX_CONSTANTS ? f->constantValueLength : ZR_JIT_MAX_CONSTANTS;
    TZrUInt32 size = f->stackSize < ZR_JIT_MAX_SLOTS ? f->stackSize : ZR_JIT_MAX_SLOTS;
    if (!region && (f->stackSize > size || f->constantValueLength > count)) return ZR_FALSE;
    SZrJitFrame frame = {state, f, base, slots, region, &ctx};
    ctx.prepare = execution_jit_prepare;
    ctx.literals = execution_jit_literals;
    ctx.frame = &frame;
    ctx.field = execution_jit_field;
    ctx.startPc = pc;
    ctx.entryKind = kind;
    if (kind == ZR_JIT_CALL_RESUME && pc && f->callSiteCaches) {
        const TZrInstruction call = f->instructionsList[pc - 1];
        TZrUInt32 site = call.instruction.operationCode == ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8)
                ? call.instruction.operand.operand0[0] : call.instruction.operand.operand1[0];
        if (site < f->callSiteCacheLength && (call.instruction.operationCode == ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8) ||
                call.instruction.operationCode == ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL))) {
            const SZrFunctionCallSiteCacheEntry *entry = &f->callSiteCaches[site];
            ctx.callTarget = entry->binding.contract.signatureHash ^ entry->binding.target.targetGeneration;
            if (entry->picSlotCount == 1) ctx.receiverShape = entry->picSlots[0].cachedReceiverShapeId;
        }
    }
    ctx.fuel = fuel;
    ctx.abi = ZR_JIT_ENTRY_ABI;
    SZrJitBodyView view = { f->instructionsList, NULL, f->moduleSignatureHash, f->callBindingGeneration,
            f->sourceCallableIdentity.canonicalSignatureHash, 0, f->sourceCallableIdentity.symbolId,
            f->instructionsLength, count, size, f->parameterCount, region };
    if (!state->global->jitDispatch(state->global->jitRuntime, &view, &ctx, exitState)) return ZR_FALSE;
    /* An invalid provider result after a field store cannot be replayed. */
    TZrUInt64 dirty = exitState->nulls | exitState->written;
    if (exitState->resumePc >= f->instructionsLength || exitState->executed > fuel || (dirty & ~ctx.writable)) ZR_ABORT();
    while (dirty) {
        TZrUInt32 i = execution_jit_low_bit(dirty);
        if (exitState->nulls & ((TZrUInt64)1 << i)) ZrCore_Value_ResetAsNull(slots[i]);
        else ZrCore_Value_InitAsInt(state, slots[i], ctx.slots[i]);
        dirty &= dirty - 1;
    }
    return ZR_TRUE;
}
