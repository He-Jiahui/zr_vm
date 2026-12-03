#include "compiler/compiler_internal.h"
#include "compiler/semantic/compiler_semantic_ir_scalar_scratch_internal.h"
#include "compiler/semantic/compiler_semantic_compare.h"
#include "compiler/semantic/compiler_semantic_scalar_result.h"

SZrCompilerSemanticIrSlot *compiler_semantic_ir_find_slot(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot) {
    TZrSize index;

    if (cs == ZR_NULL || !cs->preSemanticIrSlots.isValid) {
        return ZR_NULL;
    }
    for (index = cs->preSemanticIrSlots.length; index > 0U; index--) {
        SZrCompilerSemanticIrSlot *slot =
                (SZrCompilerSemanticIrSlot *)ZrCore_Array_Get(
                        &cs->preSemanticIrSlots, index - 1U);
        if (slot != ZR_NULL && slot->stackSlot == stackSlot) {
            /* A record without a place marks the slot as forgotten: it hides
             * every older occupant and reads like a never-recorded slot. */
            return slot->placeId != ZR_PLACE_ID_INVALID ? slot : ZR_NULL;
        }
    }
    return ZR_NULL;
}

static TZrBool compiler_semantic_ir_slot_is_forgotten(
        const SZrCompilerState *cs,
        TZrUInt32 stackSlot) {
    for (TZrSize index = cs->preSemanticIrSlots.length; index > 0U; index--) {
        const SZrCompilerSemanticIrSlot *slot =
                (const SZrCompilerSemanticIrSlot *)ZrCore_Array_Get(
                        (SZrArray *)&cs->preSemanticIrSlots, index - 1U);
        if (slot != ZR_NULL && slot->stackSlot == stackSlot) {
            return (TZrBool)(slot->placeId == ZR_PLACE_ID_INVALID);
        }
    }
    return ZR_FALSE;
}

static void compiler_semantic_ir_push_forgotten_slot(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot) {
    SZrCompilerSemanticIrSlot slot;

    memset(&slot, 0, sizeof(slot));
    slot.stackSlot = stackSlot;
    slot.placeId = ZR_PLACE_ID_INVALID;
    slot.valueId = ZR_VALUE_ID_INVALID;
    slot.typeId = ZR_SEMANTIC_ID_INVALID;
    slot.symbolId = ZR_SEMANTIC_ID_INVALID;
    slot.loanId = ZR_SEMANTIC_LOAN_ID_INVALID;
    slot.regionId = ZR_SEMANTIC_REGION_ID_INVALID;
    ZrCore_Array_Push(cs->state, &cs->preSemanticIrSlots, &slot);
}

void compiler_semantic_ir_forget_unrecorded_result(
        SZrCompilerState *cs,
        TZrUInt32 resultSlot,
        const SZrInferredType *resultType) {
    const SZrCompilerSemanticIrSlot *existing;
    const SZrParserPlace *place;
    const SZrCanonicalTypeNode *type;

    if (cs == ZR_NULL || !cs->preSemanticIrInitialized ||
        cs->preSemanticIrCfgTerminated || resultSlot == ZR_PARSER_SLOT_NONE) {
        return;
    }
    /* The declaration, not the last value written, types a live named local. */
    for (TZrSize index = cs->localVars.length; index > 0U; index--) {
        const SZrFunctionLocalVariable *local =
                (const SZrFunctionLocalVariable *)ZrCore_Array_Get(
                        &cs->localVars, index - 1U);
        if (local != ZR_NULL && local->stackSlot == resultSlot &&
            local->name != ZR_NULL && local->offsetDead == 0) {
            return;
        }
    }
    existing = compiler_semantic_ir_find_slot(cs, resultSlot);
    if (existing == ZR_NULL) {
        /* Mark a fresh slot too: a later copy out of it must be able to tell an
         * unrecorded call result from an expression that never had a record. */
        if (!compiler_semantic_ir_slot_is_forgotten(cs, resultSlot)) {
            compiler_semantic_ir_push_forgotten_slot(cs, resultSlot);
        }
        return;
    }
    /* A temporary still awaiting its first value is a reserved merge place and
     * has no stale type or symbol to leak. */
    place = ZrParser_PlaceGraph_Get(&cs->preSemanticIr.places, existing->placeId);
    if (place != ZR_NULL && place->base.kind == ZR_PARSER_PLACE_BASE_TEMPORARY &&
        existing->valueId == ZR_VALUE_ID_INVALID) {
        return;
    }
    /* Keep a record whose primitive type is also the proven result type. */
    type = ZrParser_CanonicalType_Find(cs->semanticContext, existing->typeId);
    if (resultType != ZR_NULL && type != ZR_NULL &&
        type->kind == ZR_CANONICAL_TYPE_PRIMITIVE &&
        type->data.primitive.valueType == resultType->baseType &&
        resultType->ownershipQualifier == ZR_OWNERSHIP_QUALIFIER_NONE &&
        resultType->referenceAccess == ZR_REFERENCE_ACCESS_NONE &&
        !resultType->isNullable) {
        return;
    }
    compiler_semantic_ir_push_forgotten_slot(cs, resultSlot);
}

static TZrValueId compiler_semantic_ir_value_for_place(
        SZrCompilerState *cs,
        TZrPlaceId placeId) {
    TZrSize index;

    if (cs == ZR_NULL || placeId == ZR_PLACE_ID_INVALID ||
        !cs->preSemanticIrSlots.isValid) {
        return ZR_VALUE_ID_INVALID;
    }
    for (index = cs->preSemanticIrSlots.length; index > 0U; index--) {
        const SZrCompilerSemanticIrSlot *slot =
                (const SZrCompilerSemanticIrSlot *)ZrCore_Array_Get(
                        &cs->preSemanticIrSlots, index - 1U);
        if (slot != ZR_NULL && slot->placeId == placeId &&
            slot->valueId != ZR_VALUE_ID_INVALID) {
            return slot->valueId;
        }
    }
    return ZR_VALUE_ID_INVALID;
}

TZrValueId compiler_semantic_ir_slot_value(SZrCompilerState *cs,
                                           TZrUInt32 stackSlot) {
    const SZrCompilerSemanticIrSlot *slot =
            compiler_semantic_ir_find_slot(cs, stackSlot);
    return slot == ZR_NULL ? ZR_VALUE_ID_INVALID : slot->valueId;
}

TZrBool compiler_semantic_ir_get_slot_identity(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        SZrCompilerSemanticIrSlotIdentity *outIdentity) {
    SZrCompilerSemanticIrSlot *slot;
    const SZrParserPlace *place;

    if (outIdentity == ZR_NULL) {
        return ZR_FALSE;
    }
    memset(outIdentity, 0, sizeof(*outIdentity));
    if (cs == ZR_NULL || !cs->preSemanticIrInitialized) {
        return ZR_FALSE;
    }

    slot = compiler_semantic_ir_find_slot(cs, stackSlot);
    if (slot == ZR_NULL || slot->typeId == ZR_SEMANTIC_ID_INVALID ||
        slot->symbolId == ZR_SEMANTIC_ID_INVALID ||
        slot->placeId == ZR_PLACE_ID_INVALID) {
        return ZR_FALSE;
    }
    place = ZrParser_PlaceGraph_Get(&cs->preSemanticIr.places, slot->placeId);
    if (place == ZR_NULL) {
        return ZR_FALSE;
    }

    outIdentity->typeId = slot->typeId;
    outIdentity->symbolId = slot->symbolId;
    outIdentity->placeId = slot->placeId;
    outIdentity->declarationRange = place->sourceRange;
    return ZR_TRUE;
}

static TZrBool compiler_semantic_ir_slot_is_unique_owner(
        const SZrCompilerState *cs,
        const SZrCompilerSemanticIrSlot *slot) {
    const SZrCanonicalTypeNode *type;

    if (cs == ZR_NULL || cs->semanticContext == ZR_NULL || slot == ZR_NULL ||
        slot->typeId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }
    type = ZrParser_CanonicalType_Find(cs->semanticContext, slot->typeId);
    return (TZrBool)(type != ZR_NULL &&
                     type->kind == ZR_CANONICAL_TYPE_OWNER &&
                     type->data.owner.ownerKind == ZR_CANONICAL_OWNER_UNIQUE);
}

static TZrBool compiler_semantic_ir_type_is_scalar(
        const SZrCompilerState *cs,
        TZrTypeId typeId) {
    const SZrCanonicalTypeNode *type;
    if (cs == ZR_NULL || cs->semanticContext == ZR_NULL ||
        typeId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }
    type = ZrParser_CanonicalType_Find(cs->semanticContext, typeId);
    return (TZrBool)(type != ZR_NULL &&
                     type->kind == ZR_CANONICAL_TYPE_PRIMITIVE);
}

static TZrUInt32 compiler_semantic_ir_numeric_type_token(
        const SZrCompilerState *cs, TZrTypeId typeId) {
    const SZrCanonicalTypeNode *type;
    if (cs == ZR_NULL || cs->semanticContext == ZR_NULL ||
        typeId == ZR_SEMANTIC_ID_INVALID) return 0u;
    type = ZrParser_CanonicalType_Find(cs->semanticContext, typeId);
    return type != ZR_NULL && type->kind == ZR_CANONICAL_TYPE_PRIMITIVE &&
                   ZR_VALUE_IS_TYPE_NUMBER(type->data.primitive.valueType)
            ? (TZrUInt32)type->data.primitive.valueType : 0u;
}

static TZrBool compiler_semantic_ir_is_receiver_loan(
        const SZrCompilerState *cs,
        TZrLoanId loanId) {
    if (cs == ZR_NULL || loanId == ZR_SEMANTIC_LOAN_ID_INVALID ||
        !cs->preSemanticIrReceiverLoanIds.isValid) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0U;
         index < cs->preSemanticIrReceiverLoanIds.length;
         index++) {
        const TZrLoanId *receiverLoanId =
                (const TZrLoanId *)ZrCore_Array_Get(
                        (SZrArray *)&cs->preSemanticIrReceiverLoanIds, index);
        if (receiverLoanId != ZR_NULL && *receiverLoanId == loanId) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static TZrBool compiler_semantic_ir_is_contiguous_view_source_loan(
        const SZrCompilerState *cs,
        TZrLoanId loanId) {
    TZrSize index;

    if (cs == ZR_NULL || loanId == ZR_SEMANTIC_LOAN_ID_INVALID ||
        !cs->preSemanticIr.contiguousViewFacts.isValid) {
        return ZR_FALSE;
    }
    for (index = 0U;
         index < cs->preSemanticIr.contiguousViewFacts.length;
         index++) {
        const SZrSemanticContiguousViewFact *fact =
                ZrParser_SemanticIr_ContiguousViewFactAt(
                        &cs->preSemanticIr, index);
        if (fact != ZR_NULL && fact->sourceLoanId == loanId) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

TZrBool compiler_semantic_ir_emit(
        SZrCompilerState *cs,
        const SZrSemanticIrInstructionSpec *spec) {
    if (cs == ZR_NULL || spec == ZR_NULL || !cs->preSemanticIrInitialized) {
        return ZR_FALSE;
    }
    if (cs->preSemanticIrCfgTerminated) {
        return ZR_TRUE;
    }
    cs->preSemanticIrValidated = ZR_FALSE;
    return (TZrBool)(ZrParser_SemanticIr_Emit(&cs->preSemanticIr, spec) !=
                     ZR_SEMANTIC_INSTRUCTION_ID_INVALID);
}

TZrBool compiler_semantic_ir_record_iterator_yield(
        SZrCompilerState *cs,
        TZrTypeId elementTypeId,
        SZrFileRange sourceRange) {
    SZrSemanticIrInstructionSpec spec;
    TZrValueId valueId;

    if (cs == ZR_NULL || !cs->preSemanticIrInitialized ||
        elementTypeId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }

    valueId = ZrParser_SemanticIr_AddValue(
            &cs->preSemanticIr, elementTypeId, sourceRange);
    if (valueId == ZR_VALUE_ID_INVALID) {
        return ZR_FALSE;
    }

    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_YIELD_VALUE;
    spec.typeId = elementTypeId;
    spec.valueId = valueId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_FALSE;
    }

    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_YIELD_SUSPEND;
    spec.valueId = valueId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_FALSE;
    }

    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_YIELD_RESUME;
    spec.valueId = valueId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    return compiler_semantic_ir_emit(cs, &spec);
}

TZrBool compiler_semantic_ir_record_iterator_complete(
        SZrCompilerState *cs,
        SZrFileRange sourceRange) {
    SZrSemanticIrInstructionSpec spec;

    if (cs == ZR_NULL || !cs->preSemanticIrInitialized) {
        return ZR_FALSE;
    }

    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_ITERATOR_COMPLETE;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    return compiler_semantic_ir_emit(cs, &spec);
}

static const SZrSemanticIrInstruction *compiler_semantic_ir_last_instruction(
        const SZrCompilerState *cs) {
    if (cs == ZR_NULL || !cs->preSemanticIrInitialized ||
        cs->preSemanticIr.instructions.length == 0U) {
        return ZR_NULL;
    }
    return ZrParser_SemanticIr_InstructionAt(
            &cs->preSemanticIr,
            cs->preSemanticIr.instructions.length - 1U);
}

static EZrInstructionCode compiler_semantic_ir_exec_opcode(
        const SZrSemanticIrInstruction *instruction) {
    if (instruction == ZR_NULL) {
        return ZR_INSTRUCTION_ENUM(ENUM_MAX);
    }
    switch (instruction->opcode) {
        case ZR_SEMANTIC_IR_CONSTANT:
            return ZR_INSTRUCTION_ENUM(GET_CONSTANT);
        case ZR_SEMANTIC_IR_LOAD:
            return ZR_INSTRUCTION_ENUM(GET_STACK);
        case ZR_SEMANTIC_IR_STORE:
            return ZR_INSTRUCTION_ENUM(SET_STACK);
        case ZR_SEMANTIC_IR_MOVE:
            return ZR_INSTRUCTION_ENUM(OWN_UNIQUE);
        case ZR_SEMANTIC_IR_DROP:
            return ZR_INSTRUCTION_ENUM(OWN_DROP);
        case ZR_SEMANTIC_IR_BORROW_SHARED:
            return ZR_INSTRUCTION_ENUM(OWN_VIEW_SHARED);
        case ZR_SEMANTIC_IR_BORROW_MUT:
            return ZR_INSTRUCTION_ENUM(OWN_VIEW_MUT);
        case ZR_SEMANTIC_IR_OWN_CONSTRUCT:
            switch (instruction->ownershipOperation) {
                case ZR_SEMANTIC_OWNERSHIP_UNIQUE:
                    return ZR_INSTRUCTION_ENUM(OWN_UNIQUE);
                case ZR_SEMANTIC_OWNERSHIP_SHARE:
                    return ZR_INSTRUCTION_ENUM(OWN_SHARE);
                case ZR_SEMANTIC_OWNERSHIP_DEGRADE:
                    return ZR_INSTRUCTION_ENUM(OWN_DEGRADE);
                case ZR_SEMANTIC_OWNERSHIP_WAKE:
                    return ZR_INSTRUCTION_ENUM(OWN_WAKE);
                case ZR_SEMANTIC_OWNERSHIP_INTO_GC_BOX:
                    return ZR_INSTRUCTION_ENUM(OWN_INTO_GC_BOX);
                case ZR_SEMANTIC_OWNERSHIP_RETURN_TO_GC:
                    return ZR_INSTRUCTION_ENUM(OWN_RETURN_TO_GC);
                case ZR_SEMANTIC_OWNERSHIP_NONE:
                case ZR_SEMANTIC_OWNERSHIP_ENUM_MAX:
                default:
                    return ZR_INSTRUCTION_ENUM(ENUM_MAX);
            }
        default:
            return ZR_INSTRUCTION_ENUM(ENUM_MAX);
    }
}

static SZrCompilerSemanticIrSlot *compiler_semantic_ir_add_temporary_slot(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        SZrFileRange sourceRange,
        TZrValueId sourceValueId) {
    SZrCompilerSemanticIrSlot slot;
    SZrParserPlaceBase base;
    SZrSemanticIrInstructionSpec spec;
    const SZrSemanticIrValue *sourceValue;

    if (cs == ZR_NULL || !cs->preSemanticIrInitialized) {
        return ZR_NULL;
    }
    sourceValue = sourceValueId != ZR_VALUE_ID_INVALID
            ? ZrParser_SemanticIr_Value(&cs->preSemanticIr, sourceValueId)
            : ZR_NULL;
    if (sourceValueId != ZR_VALUE_ID_INVALID && sourceValue == ZR_NULL) {
        return ZR_NULL;
    }
    memset(&slot, 0, sizeof(slot));
    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_TEMPORARY;
    base.identity = stackSlot;
    slot.stackSlot = stackSlot;
    slot.typeId = sourceValue != ZR_NULL
            ? sourceValue->typeId : ZR_SEMANTIC_ID_INVALID;
    slot.placeId = ZrParser_PlaceGraph_AddBase(
            &cs->preSemanticIr.places,
            &base,
            slot.typeId,
            sourceRange);
    if (slot.placeId == ZR_PLACE_ID_INVALID) {
        return ZR_NULL;
    }
    slot.valueId = sourceValueId != ZR_VALUE_ID_INVALID
            ? sourceValueId
            : ZrParser_SemanticIr_AddValue(
                      &cs->preSemanticIr, ZR_SEMANTIC_ID_INVALID, sourceRange);
    if (slot.valueId == ZR_VALUE_ID_INVALID) {
        return ZR_NULL;
    }
    ZrCore_Array_Push(cs->state, &cs->preSemanticIrSlots, &slot);
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_PLACE_BASE;
    spec.typeId = slot.typeId;
    spec.placeId = slot.placeId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_NULL;
    }
    spec.opcode = ZR_SEMANTIC_IR_INITIALIZE;
    spec.valueId = slot.valueId;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_NULL;
    }
    return (SZrCompilerSemanticIrSlot *)ZrCore_Array_Get(
            &cs->preSemanticIrSlots, cs->preSemanticIrSlots.length - 1U);
}

TZrBool compiler_semantic_ir_bind_result_value(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        TZrTypeId typeId,
        TZrValueId valueId,
        SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot *existing;
    SZrCompilerSemanticIrSlot slot;
    SZrParserPlaceBase base;
    SZrSemanticIrInstructionSpec spec;

    if (cs == ZR_NULL || stackSlot == ZR_PARSER_SLOT_NONE ||
        typeId == ZR_SEMANTIC_ID_INVALID ||
        valueId == ZR_VALUE_ID_INVALID) {
        return ZR_FALSE;
    }
    existing = compiler_semantic_ir_find_slot(cs, stackSlot);
    if (existing != ZR_NULL && existing->typeId == typeId) {
        existing->valueId = valueId;
        return ZR_TRUE;
    }

    memset(&slot, 0, sizeof(slot));
    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_TEMPORARY;
    base.identity = stackSlot;
    slot.stackSlot = stackSlot;
    slot.typeId = typeId;
    slot.valueId = valueId;
    slot.placeId = ZrParser_PlaceGraph_AddBase(
            &cs->preSemanticIr.places, &base, typeId, sourceRange);
    if (slot.placeId == ZR_PLACE_ID_INVALID) {
        return ZR_FALSE;
    }
    ZrCore_Array_Push(cs->state, &cs->preSemanticIrSlots, &slot);
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_PLACE_BASE;
    spec.typeId = typeId;
    spec.placeId = slot.placeId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_FALSE;
    }
    return ZR_TRUE;
}

static SZrCompilerSemanticIrSlot *compiler_semantic_ir_materialize_slot(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot *slot =
            compiler_semantic_ir_find_slot(cs, stackSlot);
    TZrSize index;

    if (slot != ZR_NULL || cs == ZR_NULL || !cs->localVars.isValid) {
        return slot;
    }
    for (index = cs->localVars.length; index > 0U; index--) {
        const SZrFunctionLocalVariable *local =
                (const SZrFunctionLocalVariable *)ZrCore_Array_Get(
                        &cs->localVars, index - 1U);
        if (local != ZR_NULL && local->stackSlot == stackSlot &&
            local->name != ZR_NULL) {
            if (index > cs->localBindingIdentities.length) {
                break;
            }
            const SZrCompilerBindingIdentity *identity =
                    (const SZrCompilerBindingIdentity *)ZrCore_Array_Get(
                            &cs->localBindingIdentities, index - 1U);
            if (identity == ZR_NULL) {
                break;
            }
            if (compiler_semantic_ir_register_local(
                        cs,
                        local->name,
                        identity->syntaxContext,
                        stackSlot,
                        sourceRange,
                        ZR_TRUE)) {
                return compiler_semantic_ir_find_slot(cs, stackSlot);
            }
            break;
        }
    }
    return compiler_semantic_ir_add_temporary_slot(
            cs, stackSlot, sourceRange, ZR_VALUE_ID_INVALID);
}

static TZrBool compiler_semantic_ir_materialize_slot_snapshot(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        SZrFileRange sourceRange,
        SZrCompilerSemanticIrSlot *outSlot) {
    SZrCompilerSemanticIrSlot *slot;

    if (outSlot == ZR_NULL) {
        return ZR_FALSE;
    }
    slot = compiler_semantic_ir_materialize_slot(cs, stackSlot, sourceRange);
    if (slot == ZR_NULL) {
        return ZR_FALSE;
    }
    *outSlot = *slot;
    return ZR_TRUE;
}

static TZrBool compiler_semantic_ir_add_temporary_slot_snapshot(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        SZrFileRange sourceRange,
        SZrCompilerSemanticIrSlot *outSlot) {
    SZrCompilerSemanticIrSlot *slot;

    if (outSlot == ZR_NULL) {
        return ZR_FALSE;
    }
    slot = compiler_semantic_ir_add_temporary_slot(
            cs, stackSlot, sourceRange, ZR_VALUE_ID_INVALID);
    if (slot == ZR_NULL) {
        return ZR_FALSE;
    }
    *outSlot = *slot;
    return ZR_TRUE;
}

static TZrLoanId compiler_semantic_ir_begin_receiver_call_internal(
        SZrCompilerState *cs,
        TZrPlaceId receiverPlaceId,
        EZrCanonicalReceiverEffect receiverEffect,
        TZrBool useTwoPhaseMutableLoan,
        SZrFileRange sourceRange) {
    const SZrParserPlace *receiverPlace;
    SZrSemanticIrInstructionSpec spec;
    EZrSemanticLoanAccess access;
    EZrSemanticLoanPhase phase;
    TZrValueId borrowValueId;
    TZrLoanId loanId;

    if (cs == ZR_NULL || receiverPlaceId == ZR_PLACE_ID_INVALID ||
        receiverEffect == ZR_CANONICAL_RECEIVER_NONE) {
        return ZR_SEMANTIC_LOAN_ID_INVALID;
    }
    receiverPlace = ZrParser_PlaceGraph_Get(
            &cs->preSemanticIr.places, receiverPlaceId);
    if (receiverPlace == ZR_NULL) {
        return ZR_SEMANTIC_LOAN_ID_INVALID;
    }
    access = receiverEffect == ZR_CANONICAL_RECEIVER_READONLY
                     ? ZR_SEMANTIC_LOAN_SHARED
                     : ZR_SEMANTIC_LOAN_MUTABLE;
    phase = receiverEffect == ZR_CANONICAL_RECEIVER_MUTABLE &&
                    useTwoPhaseMutableLoan
                    ? ZR_SEMANTIC_LOAN_TWO_PHASE
                    : ZR_SEMANTIC_LOAN_IMMEDIATE;
    borrowValueId = ZrParser_SemanticIr_AddValue(
            &cs->preSemanticIr, receiverPlace->typeId, sourceRange);
    if (borrowValueId == ZR_VALUE_ID_INVALID) {
        return ZR_SEMANTIC_LOAN_ID_INVALID;
    }
    loanId = ZrParser_SemanticIr_AddLoanEx(
            &cs->preSemanticIr,
            receiverPlaceId,
            access,
            phase,
            1U,
            sourceRange,
            sourceRange,
            borrowValueId);
    if (loanId == ZR_SEMANTIC_LOAN_ID_INVALID) {
        return loanId;
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = phase == ZR_SEMANTIC_LOAN_TWO_PHASE
                          ? ZR_SEMANTIC_IR_RESERVE_BORROW_MUT
                          : (access == ZR_SEMANTIC_LOAN_MUTABLE
                                     ? ZR_SEMANTIC_IR_BORROW_MUT
                                     : ZR_SEMANTIC_IR_BORROW_SHARED);
    spec.typeId = receiverPlace->typeId;
    spec.placeId = receiverPlaceId;
    spec.valueId = compiler_semantic_ir_value_for_place(cs, receiverPlaceId);
    spec.resultValueId = borrowValueId;
    spec.loanId = loanId;
    spec.regionId = 1U;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_SEMANTIC_LOAN_ID_INVALID;
    }
    ZrCore_Array_Push(
            cs->state, &cs->preSemanticIrReceiverLoanIds, &loanId);
    return loanId;
}

TZrPlaceId compiler_semantic_ir_place_for_slot(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot *slot;

    if (cs == ZR_NULL || stackSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_PLACE_ID_INVALID;
    }
    slot = compiler_semantic_ir_materialize_slot(cs, stackSlot, sourceRange);
    return slot != ZR_NULL ? slot->placeId : ZR_PLACE_ID_INVALID;
}

TZrBool compiler_semantic_ir_bind_slot_to_place(
        SZrCompilerState *cs,
        TZrUInt32 stackSlot,
        TZrPlaceId placeId) {
    const SZrParserPlace *place;
    SZrCompilerSemanticIrSlot slot;

    if (cs == ZR_NULL || stackSlot == ZR_PARSER_SLOT_NONE ||
        placeId == ZR_PLACE_ID_INVALID ||
        compiler_semantic_ir_find_slot(cs, stackSlot) != ZR_NULL) {
        return ZR_FALSE;
    }
    place = ZrParser_PlaceGraph_Get(&cs->preSemanticIr.places, placeId);
    if (place == ZR_NULL) {
        return ZR_FALSE;
    }
    memset(&slot, 0, sizeof(slot));
    slot.stackSlot = stackSlot;
    slot.placeId = placeId;
    slot.valueId = ZR_VALUE_ID_INVALID;
    slot.typeId = place->typeId;
    ZrCore_Array_Push(cs->state, &cs->preSemanticIrSlots, &slot);
    return ZR_TRUE;
}

const SZrSemanticContiguousViewFact *
compiler_semantic_ir_contiguous_view_fact_for_slot(
        SZrCompilerState *cs,
        TZrUInt32 viewSlot,
        SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot *slot;

    (void)sourceRange;
    if (cs == ZR_NULL || viewSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_NULL;
    }
    slot = compiler_semantic_ir_find_slot(cs, viewSlot);
    if (slot == ZR_NULL) {
        return ZR_NULL;
    }
    return ZrParser_SemanticIr_FindContiguousViewFact(
            &cs->preSemanticIr, slot->placeId);
}

static TZrLoanId compiler_semantic_ir_begin_contiguous_source_loan(
        SZrCompilerState *cs,
        TZrPlaceId sourcePlaceId,
        EZrSemanticContiguousSourceKind sourceKind,
        TZrRegionId regionId,
        SZrFileRange sourceRange) {
    const SZrParserPlace *sourcePlace;
    EZrSemanticLoanAccess access;
    TZrValueId borrowValueId;
    TZrLoanId loanId;
    SZrSemanticIrInstructionSpec spec;

    if (cs == ZR_NULL || sourcePlaceId == ZR_PLACE_ID_INVALID ||
        (sourceKind != ZR_SEMANTIC_CONTIGUOUS_SOURCE_OWNER &&
         sourceKind != ZR_SEMANTIC_CONTIGUOUS_SOURCE_NATIVE_PINNED)) {
        return ZR_SEMANTIC_LOAN_ID_INVALID;
    }
    sourcePlace = ZrParser_PlaceGraph_Get(
            &cs->preSemanticIr.places, sourcePlaceId);
    if (sourcePlace == ZR_NULL) {
        return ZR_SEMANTIC_LOAN_ID_INVALID;
    }
    access = sourceKind == ZR_SEMANTIC_CONTIGUOUS_SOURCE_OWNER
                     ? ZR_SEMANTIC_LOAN_MUTABLE
                     : ZR_SEMANTIC_LOAN_SHARED;
    borrowValueId = ZrParser_SemanticIr_AddValue(
            &cs->preSemanticIr, sourcePlace->typeId, sourceRange);
    if (borrowValueId == ZR_VALUE_ID_INVALID) {
        return ZR_SEMANTIC_LOAN_ID_INVALID;
    }
    loanId = ZrParser_SemanticIr_AddLoanEx(
            &cs->preSemanticIr,
            sourcePlaceId,
            access,
            ZR_SEMANTIC_LOAN_IMMEDIATE,
            regionId,
            sourceRange,
            sourceRange,
            borrowValueId);
    if (loanId == ZR_SEMANTIC_LOAN_ID_INVALID) {
        return loanId;
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = access == ZR_SEMANTIC_LOAN_MUTABLE
                          ? ZR_SEMANTIC_IR_BORROW_MUT
                          : ZR_SEMANTIC_IR_BORROW_SHARED;
    spec.typeId = sourcePlace->typeId;
    spec.placeId = sourcePlaceId;
    spec.valueId = compiler_semantic_ir_value_for_place(cs, sourcePlaceId);
    spec.resultValueId = borrowValueId;
    spec.loanId = loanId;
    spec.regionId = regionId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_SEMANTIC_LOAN_ID_INVALID;
    }
    return loanId;
}

TZrBool compiler_semantic_ir_record_contiguous_view(
        SZrCompilerState *cs,
        TZrUInt32 viewSlot,
        TZrPlaceId sourcePlaceId,
        TZrUInt32 startSlot,
        TZrUInt32 lengthSlot,
        EZrSemanticContiguousSourceKind sourceKind,
        TZrRegionId regionId,
        TZrBool isReadOnly,
        TZrBool hasKnownStart,
        TZrInt64 knownStart,
        TZrBool hasKnownLength,
        TZrInt64 knownLength,
        SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot view;
    SZrCompilerSemanticIrSlot start;
    SZrCompilerSemanticIrSlot length;
    SZrSemanticContiguousViewFact fact;
    TZrLoanId sourceLoanId = ZR_SEMANTIC_LOAN_ID_INVALID;

    if (cs == ZR_NULL || sourcePlaceId == ZR_PLACE_ID_INVALID ||
        startSlot == ZR_PARSER_SLOT_NONE || lengthSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }
    if (sourceKind == ZR_SEMANTIC_CONTIGUOUS_SOURCE_OWNER ||
        sourceKind == ZR_SEMANTIC_CONTIGUOUS_SOURCE_NATIVE_PINNED) {
        for (TZrSize index = cs->preSemanticIr.contiguousViewFacts.length;
             index > 0U;
             index--) {
            const SZrSemanticContiguousViewFact *existing =
                    ZrParser_SemanticIr_ContiguousViewFactAt(
                            &cs->preSemanticIr, index - 1U);
            if (existing != ZR_NULL &&
                existing->sourcePlaceId == sourcePlaceId &&
                existing->sourceKind == sourceKind &&
                existing->sourceLoanId != ZR_SEMANTIC_LOAN_ID_INVALID) {
                sourceLoanId = existing->sourceLoanId;
                break;
            }
        }
        if (sourceLoanId == ZR_SEMANTIC_LOAN_ID_INVALID) {
            sourceLoanId = compiler_semantic_ir_begin_contiguous_source_loan(
                    cs,
                    sourcePlaceId,
                    sourceKind,
                    regionId,
                    sourceRange);
            if (sourceLoanId == ZR_SEMANTIC_LOAN_ID_INVALID) {
                return ZR_FALSE;
            }
        }
    }

    if (!compiler_semantic_ir_add_temporary_slot_snapshot(
                cs, viewSlot, sourceRange, &view) ||
        !compiler_semantic_ir_materialize_slot_snapshot(
                cs, startSlot, sourceRange, &start) ||
        !compiler_semantic_ir_materialize_slot_snapshot(
                cs, lengthSlot, sourceRange, &length)) {
        return ZR_FALSE;
    }

    memset(&fact, 0, sizeof(fact));
    fact.viewPlaceId = view.placeId;
    fact.viewValueId = view.valueId;
    fact.sourcePlaceId = sourcePlaceId;
    fact.startValueId = start.valueId;
    fact.lengthValueId = length.valueId;
    fact.regionId = regionId;
    fact.sourceLoanId = sourceLoanId;
    fact.sourceKind = sourceKind;
    fact.isReadOnly = isReadOnly;
    fact.hasKnownStart = hasKnownStart;
    fact.hasKnownLength = hasKnownLength;
    fact.knownStart = knownStart;
    fact.knownLength = knownLength;
    fact.sourceRange = sourceRange;
    return ZrParser_SemanticIr_AddContiguousViewFact(
                   &cs->preSemanticIr, &fact) !=
           ZR_SEMANTIC_CONTIGUOUS_VIEW_FACT_ID_INVALID;
}

TZrBool compiler_semantic_ir_record_bounds_fact(
        SZrCompilerState *cs,
        TZrUInt32 viewSlot,
        TZrUInt32 indexSlot,
        TZrUInt32 lengthSlot,
        TZrBool hasKnownIndex,
        TZrInt64 knownIndex,
        SZrFileRange sourceRange,
        TZrBool *outCheckElided) {
    SZrCompilerSemanticIrSlot view;
    SZrCompilerSemanticIrSlot index;
    SZrCompilerSemanticIrSlot length;
    const SZrSemanticContiguousViewFact *viewFact;
    SZrSemanticBoundsFact fact;

    if (outCheckElided != ZR_NULL) {
        *outCheckElided = ZR_FALSE;
    }
    if (cs == ZR_NULL || outCheckElided == ZR_NULL) {
        return ZR_FALSE;
    }
    if (!compiler_semantic_ir_materialize_slot_snapshot(
                cs, viewSlot, sourceRange, &view) ||
        !compiler_semantic_ir_materialize_slot_snapshot(
                cs, indexSlot, sourceRange, &index) ||
        !compiler_semantic_ir_materialize_slot_snapshot(
                cs, lengthSlot, sourceRange, &length)) {
        return ZR_FALSE;
    }
    viewFact = ZrParser_SemanticIr_FindContiguousViewFact(
            &cs->preSemanticIr, view.placeId);

    memset(&fact, 0, sizeof(fact));
    fact.contiguousViewFactId =
            viewFact != ZR_NULL
                    ? viewFact->factId
                    : ZR_SEMANTIC_CONTIGUOUS_VIEW_FACT_ID_INVALID;
    fact.viewPlaceId = view.placeId;
    fact.indexValueId = index.valueId;
    fact.lengthValueId = length.valueId;
    fact.hasKnownIndex = hasKnownIndex;
    fact.hasKnownLength =
            (TZrBool)(viewFact != ZR_NULL && viewFact->hasKnownLength);
    fact.knownIndex = knownIndex;
    fact.knownLength = fact.hasKnownLength ? viewFact->knownLength : 0;
    fact.lowerBoundProven =
            (TZrBool)(fact.hasKnownIndex && fact.knownIndex >= 0);
    fact.upperBoundProven =
            (TZrBool)(fact.hasKnownIndex && fact.hasKnownLength &&
                      fact.knownIndex < fact.knownLength);
    fact.checkElided =
            (TZrBool)(fact.lowerBoundProven && fact.upperBoundProven);
    fact.proofKind = fact.checkElided
                             ? ZR_SEMANTIC_BOUNDS_PROOF_CONSTANT_RANGE
                             : ZR_SEMANTIC_BOUNDS_PROOF_RUNTIME_CHECK;
    fact.sourceRange = sourceRange;
    if (ZrParser_SemanticIr_AddBoundsFact(&cs->preSemanticIr, &fact) ==
        ZR_SEMANTIC_BOUNDS_FACT_ID_INVALID) {
        return ZR_FALSE;
    }
    *outCheckElided = fact.checkElided;
    return ZR_TRUE;
}

static TZrBool compiler_semantic_ir_propagate_contiguous_view(
        SZrCompilerState *cs,
        TZrUInt32 destinationSlot,
        TZrUInt32 sourceSlot,
        SZrFileRange sourceRange) {
    const SZrSemanticContiguousViewFact *sourceFact;
    SZrCompilerSemanticIrSlot destination;
    SZrSemanticContiguousViewFact copiedFact;

    sourceFact = compiler_semantic_ir_contiguous_view_fact_for_slot(
            cs, sourceSlot, sourceRange);
    if (sourceFact == ZR_NULL) {
        return ZR_TRUE;
    }
    copiedFact = *sourceFact;
    if (!compiler_semantic_ir_materialize_slot_snapshot(
                cs, destinationSlot, sourceRange, &destination)) {
        return ZR_FALSE;
    }
    copiedFact.factId = ZR_SEMANTIC_CONTIGUOUS_VIEW_FACT_ID_INVALID;
    copiedFact.viewPlaceId = destination.placeId;
    copiedFact.viewValueId = destination.valueId;
    copiedFact.sourceRange = sourceRange;
    return ZrParser_SemanticIr_AddContiguousViewFact(
                   &cs->preSemanticIr, &copiedFact) !=
           ZR_SEMANTIC_CONTIGUOUS_VIEW_FACT_ID_INVALID;
}

TZrPlaceId compiler_semantic_ir_project_field(
        SZrCompilerState *cs,
        TZrPlaceId parentPlaceId,
        TZrSymbolId fieldIdentity,
        SZrFileRange sourceRange) {
    SZrParserPlaceProjection projection;
    SZrSemanticIrInstructionSpec spec;
    TZrPlaceId placeId;

    if (cs == ZR_NULL || parentPlaceId == ZR_PLACE_ID_INVALID ||
        fieldIdentity == ZR_SEMANTIC_ID_INVALID) {
        return ZR_PLACE_ID_INVALID;
    }
    memset(&projection, 0, sizeof(projection));
    projection.kind = ZR_PARSER_PLACE_PROJECTION_FIELD;
    projection.data.symbolId = fieldIdentity;
    placeId = ZrParser_PlaceGraph_Project(
            &cs->preSemanticIr.places,
            parentPlaceId,
            &projection,
            ZR_SEMANTIC_ID_INVALID,
            sourceRange);
    if (placeId == ZR_PLACE_ID_INVALID) {
        return placeId;
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_PLACE_PROJECT;
    spec.placeId = placeId;
    spec.symbolId = fieldIdentity;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_PLACE_ID_INVALID;
    }
    return placeId;
}

TZrPlaceId compiler_semantic_ir_project_index(
        SZrCompilerState *cs,
        TZrPlaceId parentPlaceId,
        TZrUInt32 indexStackSlot,
        SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot *indexSlot;
    SZrParserPlaceProjection projection;
    SZrSemanticIrInstructionSpec spec;
    TZrPlaceId placeId;

    if (cs == ZR_NULL || parentPlaceId == ZR_PLACE_ID_INVALID ||
        indexStackSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_PLACE_ID_INVALID;
    }
    indexSlot = compiler_semantic_ir_materialize_slot(
            cs, indexStackSlot, sourceRange);
    if (indexSlot == ZR_NULL || indexSlot->valueId == ZR_VALUE_ID_INVALID) {
        return ZR_PLACE_ID_INVALID;
    }
    memset(&projection, 0, sizeof(projection));
    projection.kind = ZR_PARSER_PLACE_PROJECTION_INDEX;
    projection.data.valueId = indexSlot->valueId;
    placeId = ZrParser_PlaceGraph_Project(
            &cs->preSemanticIr.places,
            parentPlaceId,
            &projection,
            ZR_SEMANTIC_ID_INVALID,
            sourceRange);
    if (placeId == ZR_PLACE_ID_INVALID) {
        return placeId;
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_PLACE_PROJECT;
    spec.placeId = placeId;
    spec.auxiliaryValueId = indexSlot->valueId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_PLACE_ID_INVALID;
    }
    return placeId;
}

TZrLoanId compiler_semantic_ir_begin_receiver_call_place(
        SZrCompilerState *cs,
        TZrPlaceId receiverPlaceId,
        EZrCanonicalReceiverEffect receiverEffect,
        SZrFileRange sourceRange) {
    return compiler_semantic_ir_begin_receiver_call_internal(
            cs, receiverPlaceId, receiverEffect, ZR_TRUE, sourceRange);
}

TZrLoanId compiler_semantic_ir_begin_receiver_call(
        SZrCompilerState *cs,
        TZrUInt32 receiverSlot,
        EZrCanonicalReceiverEffect receiverEffect,
        SZrFileRange sourceRange) {
    TZrPlaceId receiverPlaceId = compiler_semantic_ir_place_for_slot(
            cs, receiverSlot, sourceRange);
    return compiler_semantic_ir_begin_receiver_call_internal(
            cs, receiverPlaceId, receiverEffect, ZR_TRUE, sourceRange);
}

TZrBool compiler_semantic_ir_activate_receiver_call(
        SZrCompilerState *cs,
        TZrLoanId loanId,
        SZrFileRange sourceRange) {
    const SZrSemanticIrLoanFact *loan;
    SZrSemanticIrInstructionSpec spec;

    if (cs == ZR_NULL || loanId == ZR_SEMANTIC_LOAN_ID_INVALID) {
        return ZR_TRUE;
    }
    loan = ZrParser_SemanticIr_Loan(&cs->preSemanticIr, loanId);
    if (loan == ZR_NULL || loan->phase == ZR_SEMANTIC_LOAN_IMMEDIATE) {
        return loan != ZR_NULL;
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_ACTIVATE_LOAN;
    spec.placeId = loan->sourcePlaceId;
    spec.loanId = loanId;
    spec.regionId = loan->regionId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    return compiler_semantic_ir_emit(cs, &spec);
}

TZrBool compiler_semantic_ir_project_receiver_call_result(
        SZrCompilerState *cs,
        TZrLoanId loanId,
        TZrUInt32 resultSlot,
        SZrFileRange sourceRange) {
    const SZrSemanticIrLoanFact *loan;
    const SZrParserPlace *sourcePlace;
    SZrCompilerSemanticIrSlot result;
    SZrSemanticIrInstructionSpec spec;
    TZrTypeId sourceTypeId;
    TZrValueId createdByValueId;
    TZrRegionId regionId;

    if (cs == ZR_NULL || loanId == ZR_SEMANTIC_LOAN_ID_INVALID ||
        resultSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }
    loan = ZrParser_SemanticIr_Loan(&cs->preSemanticIr, loanId);
    if (loan == ZR_NULL || loan->createdByValueId == ZR_VALUE_ID_INVALID) {
        return ZR_FALSE;
    }
    sourcePlace = ZrParser_PlaceGraph_Get(
            &cs->preSemanticIr.places, loan->sourcePlaceId);
    if (sourcePlace == ZR_NULL) {
        return ZR_FALSE;
    }
    sourceTypeId = sourcePlace->typeId;
    createdByValueId = loan->createdByValueId;
    regionId = loan->regionId;
    if (!compiler_semantic_ir_add_temporary_slot_snapshot(
                cs, resultSlot, sourceRange, &result)) {
        return ZR_FALSE;
    }
    {
        SZrCompilerSemanticIrSlot *storedResult =
                compiler_semantic_ir_find_slot(cs, resultSlot);
        if (storedResult == ZR_NULL) {
            return ZR_FALSE;
        }
        storedResult->loanId = loanId;
        storedResult->regionId = regionId;
    }

    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_CONVERT;
    spec.typeId = sourceTypeId;
    spec.valueId = createdByValueId;
    spec.resultValueId = result.valueId;
    spec.regionId = regionId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    return compiler_semantic_ir_emit(cs, &spec);
}

static TZrTypeId compiler_semantic_ir_reference_pointee_type_id(
        const SZrCompilerState *cs,
        TZrTypeId referenceTypeId) {
    const SZrCanonicalTypeNode *type;

    if (cs == ZR_NULL || cs->semanticContext == ZR_NULL ||
        referenceTypeId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_SEMANTIC_ID_INVALID;
    }
    type = ZrParser_CanonicalType_Find(
            cs->semanticContext, referenceTypeId);
    return type != ZR_NULL && type->kind == ZR_CANONICAL_TYPE_REF
                   ? type->data.refType.pointeeTypeId
                   : ZR_SEMANTIC_ID_INVALID;
}

static void compiler_semantic_ir_set_slot_type(
        SZrCompilerState *cs,
        SZrCompilerSemanticIrSlot *slot,
        TZrTypeId typeId) {
    SZrSemanticIrValue *value;

    if (cs == ZR_NULL || slot == ZR_NULL) {
        return;
    }
    slot->typeId = typeId;
    value = slot->valueId != ZR_VALUE_ID_INVALID
                    ? (SZrSemanticIrValue *)ZrCore_Array_Get(
                              &cs->preSemanticIr.values,
                              (TZrSize)slot->valueId - 1U)
                    : ZR_NULL;
    if (value != ZR_NULL) {
        value->typeId = typeId;
    }
}

TZrBool compiler_semantic_ir_record_property_ref_get(
        SZrCompilerState *cs,
        TZrUInt32 receiverSlot,
        TZrUInt32 resultSlot,
        const SZrTypeMemberInfo *propertyMember,
        const SZrTypeMemberInfo *getterAccessor,
        SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot receiver;
    SZrCompilerSemanticIrSlot result;
    const SZrSemanticIrLoanFact *loan = ZR_NULL;
    SZrSemanticIrInstructionSpec spec;
    TZrLoanId loanId = ZR_SEMANTIC_LOAN_ID_INVALID;
    TZrRegionId regionId = 1U;
    TZrValueId receiverValueId;

    if (propertyMember == ZR_NULL ||
        propertyMember->structuredReturnType.referenceAccess ==
                ZR_REFERENCE_ACCESS_NONE) {
        return ZR_TRUE;
    }
    if (cs == ZR_NULL || getterAccessor == ZR_NULL ||
        receiverSlot == ZR_PARSER_SLOT_NONE ||
        resultSlot == ZR_PARSER_SLOT_NONE ||
        propertyMember->symbolId == ZR_SEMANTIC_ID_INVALID ||
        getterAccessor->symbolId == ZR_SEMANTIC_ID_INVALID ||
        propertyMember->propertyValueTypeId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }
    if (!compiler_semantic_ir_materialize_slot_snapshot(
                cs, receiverSlot, sourceRange, &receiver)) {
        return ZR_FALSE;
    }
    if (!compiler_semantic_ir_add_temporary_slot_snapshot(
                cs, resultSlot, sourceRange, &result)) {
        return ZR_FALSE;
    }
    {
        SZrCompilerSemanticIrSlot *storedResult =
                compiler_semantic_ir_find_slot(cs, resultSlot);
        if (storedResult == ZR_NULL) {
            return ZR_FALSE;
        }
        compiler_semantic_ir_set_slot_type(
                cs, storedResult, propertyMember->propertyValueTypeId);
    }
    receiverValueId = receiver.valueId;
    if (getterAccessor->receiverEffect != ZR_CANONICAL_RECEIVER_NONE) {
        loanId = compiler_semantic_ir_begin_receiver_call_internal(
                cs,
                receiver.placeId,
                getterAccessor->receiverEffect,
                ZR_FALSE,
                sourceRange);
        if (loanId == ZR_SEMANTIC_LOAN_ID_INVALID) {
            return ZR_FALSE;
        }
        loan = ZrParser_SemanticIr_Loan(&cs->preSemanticIr, loanId);
        if (loan == ZR_NULL) {
            return ZR_FALSE;
        }
        if (!compiler_semantic_ir_activate_receiver_call(
                    cs, loanId, sourceRange)) {
            return ZR_FALSE;
        }
        regionId = loan->regionId;
        receiverValueId = loan->createdByValueId;
    }
    {
        SZrCompilerSemanticIrSlot *storedResult =
                compiler_semantic_ir_find_slot(cs, resultSlot);
        if (storedResult == ZR_NULL) {
            return ZR_FALSE;
        }
        storedResult->loanId = loanId;
        storedResult->regionId = regionId;
    }

    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_PROPERTY_REF_GET;
    spec.typeId = propertyMember->propertyValueTypeId;
    spec.placeId = receiver.placeId;
    spec.valueId = receiverValueId;
    spec.resultValueId = result.valueId;
    spec.symbolId = propertyMember->symbolId;
    spec.accessorSymbolId = getterAccessor->symbolId;
    spec.loanId = loanId;
    spec.regionId = regionId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    return compiler_semantic_ir_emit(cs, &spec);
}

static TZrPlaceId compiler_semantic_ir_project_dereference(
        SZrCompilerState *cs,
        const SZrCompilerSemanticIrSlot *reference,
        TZrTypeId pointeeTypeId,
        SZrFileRange sourceRange,
        TZrValueId *outDereferenceValueId) {
    SZrParserPlaceProjection projection;
    SZrSemanticIrInstructionSpec spec;
    TZrPlaceId placeId;
    TZrValueId valueId;

    if (outDereferenceValueId != ZR_NULL) {
        *outDereferenceValueId = ZR_VALUE_ID_INVALID;
    }
    if (cs == ZR_NULL || reference == ZR_NULL ||
        reference->placeId == ZR_PLACE_ID_INVALID ||
        reference->valueId == ZR_VALUE_ID_INVALID ||
        pointeeTypeId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_PLACE_ID_INVALID;
    }
    memset(&projection, 0, sizeof(projection));
    projection.kind = ZR_PARSER_PLACE_PROJECTION_DEREFERENCE;
    placeId = ZrParser_PlaceGraph_Project(
            &cs->preSemanticIr.places,
            reference->placeId,
            &projection,
            pointeeTypeId,
            sourceRange);
    valueId = ZrParser_SemanticIr_AddValue(
            &cs->preSemanticIr, pointeeTypeId, sourceRange);
    if (placeId == ZR_PLACE_ID_INVALID ||
        valueId == ZR_VALUE_ID_INVALID) {
        return ZR_PLACE_ID_INVALID;
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_DEREFERENCE;
    spec.typeId = pointeeTypeId;
    spec.placeId = placeId;
    spec.valueId = reference->valueId;
    spec.resultValueId = valueId;
    spec.loanId = reference->loanId;
    spec.regionId = reference->regionId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_PLACE_ID_INVALID;
    }
    if (outDereferenceValueId != ZR_NULL) {
        *outDereferenceValueId = valueId;
    }
    return placeId;
}

TZrBool compiler_semantic_ir_record_property_ref_load(
        SZrCompilerState *cs,
        TZrUInt32 referenceSlot,
        TZrUInt32 targetSlot,
        SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot reference;
    SZrCompilerSemanticIrSlot target;
    SZrSemanticIrInstructionSpec spec;
    TZrTypeId pointeeTypeId;
    TZrPlaceId placeId;
    TZrValueId dereferenceValueId;
    TZrValueId loadedValueId;

    {
        SZrCompilerSemanticIrSlot *storedReference =
                compiler_semantic_ir_materialize_slot(cs, referenceSlot, sourceRange);
        if (storedReference == ZR_NULL) {
            return ZR_FALSE;
        }
        reference = *storedReference;
    }
    if (reference.valueId == ZR_VALUE_ID_INVALID) {
        return ZR_FALSE;
    }
    pointeeTypeId = compiler_semantic_ir_reference_pointee_type_id(
            cs, reference.typeId);
    placeId = compiler_semantic_ir_project_dereference(
            cs,
            &reference,
            pointeeTypeId,
            sourceRange,
            &dereferenceValueId);
    loadedValueId = ZrParser_SemanticIr_AddValue(
            &cs->preSemanticIr, pointeeTypeId, sourceRange);
    if (placeId == ZR_PLACE_ID_INVALID ||
        loadedValueId == ZR_VALUE_ID_INVALID) {
        return ZR_FALSE;
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_LOAD;
    spec.typeId = pointeeTypeId;
    spec.placeId = placeId;
    spec.valueId = dereferenceValueId;
    spec.resultValueId = loadedValueId;
    spec.loanId = reference.loanId;
    spec.regionId = reference.regionId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_FALSE;
    }
    memset(&target, 0, sizeof(target));
    target.stackSlot = targetSlot;
    target.placeId = placeId;
    target.valueId = loadedValueId;
    target.typeId = pointeeTypeId;
    target.regionId = reference.regionId;
    ZrCore_Array_Push(cs->state, &cs->preSemanticIrSlots, &target);
    return compiler_semantic_ir_end_receiver_call(
            cs, reference.loanId, sourceRange);
}

TZrBool compiler_semantic_ir_record_property_ref_store(
        SZrCompilerState *cs,
        TZrUInt32 referenceSlot,
        TZrUInt32 sourceSlot,
        SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot reference;
    SZrCompilerSemanticIrSlot source;
    SZrSemanticIrInstructionSpec spec;
    TZrTypeId pointeeTypeId;
    TZrPlaceId placeId;
    TZrValueId dereferenceValueId;

    if (!compiler_semantic_ir_materialize_slot_snapshot(
                cs, sourceSlot, sourceRange, &source)) {
        return ZR_FALSE;
    }
    {
        SZrCompilerSemanticIrSlot *storedReference =
                compiler_semantic_ir_materialize_slot(cs, referenceSlot, sourceRange);
        if (storedReference == ZR_NULL) {
            return ZR_FALSE;
        }
        reference = *storedReference;
    }
    if (source.valueId == ZR_VALUE_ID_INVALID) {
        return ZR_FALSE;
    }
    pointeeTypeId = compiler_semantic_ir_reference_pointee_type_id(
            cs, reference.typeId);
    placeId = compiler_semantic_ir_project_dereference(
            cs,
            &reference,
            pointeeTypeId,
            sourceRange,
            &dereferenceValueId);
    if (placeId == ZR_PLACE_ID_INVALID) {
        return ZR_FALSE;
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_STORE;
    spec.typeId = pointeeTypeId;
    spec.placeId = placeId;
    spec.valueId = source.valueId;
    spec.auxiliaryValueId = dereferenceValueId;
    spec.loanId = reference.loanId;
    spec.regionId = reference.regionId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_FALSE;
    }
    return compiler_semantic_ir_end_receiver_call(
            cs, reference.loanId, sourceRange);
}

TZrBool compiler_semantic_ir_end_receiver_call(
        SZrCompilerState *cs,
        TZrLoanId loanId,
        SZrFileRange sourceRange) {
    const SZrSemanticIrLoanFact *loan;
    SZrSemanticIrInstructionSpec spec;

    if (cs == ZR_NULL || loanId == ZR_SEMANTIC_LOAN_ID_INVALID) {
        return ZR_TRUE;
    }
    loan = ZrParser_SemanticIr_Loan(&cs->preSemanticIr, loanId);
    if (loan == ZR_NULL) {
        return ZR_FALSE;
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_END_LOAN;
    spec.placeId = loan->sourcePlaceId;
    spec.loanId = loanId;
    spec.regionId = loan->regionId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    return compiler_semantic_ir_emit(cs, &spec);
}

void compiler_semantic_ir_init(SZrCompilerState *cs) {
    SZrFileRange emptyRange;

    if (cs == ZR_NULL || cs->state == ZR_NULL) {
        return;
    }
    memset(&emptyRange, 0, sizeof(emptyRange));
    ZrParser_SemanticIrFunction_Init(
            cs->state,
            &cs->preSemanticIr,
            ZR_SEMANTIC_ID_INVALID,
            ZR_SEMANTIC_ID_INVALID);
    ZrCore_Array_Init(
            cs->state,
            &cs->preSemanticIrSlots,
            sizeof(SZrCompilerSemanticIrSlot),
            ZR_PARSER_INITIAL_CAPACITY_SMALL);
    ZrCore_Array_Init(
            cs->state,
            &cs->preSemanticIrReceiverLoanIds,
            sizeof(TZrLoanId),
            ZR_PARSER_INITIAL_CAPACITY_SMALL);
    cs->preSemanticIrInitialized = ZR_TRUE;
    cs->preSemanticIrValidated = ZR_FALSE;
    cs->preSemanticIrCfgActive = ZR_FALSE;
    cs->preSemanticIrCfgStartupSuppressed = ZR_FALSE;
    cs->preSemanticIrCfgStartupBlocked = ZR_FALSE;
    cs->preSemanticIrCfgTerminated = ZR_FALSE;
    cs->preSemanticIrCfgAbruptIsLocal = ZR_FALSE;
    cs->preSemanticIrCfgCatchUsed = ZR_FALSE;
    cs->preSemanticIrCfgBlock = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    cs->preSemanticIrCfgStart = 0U;
    cs->preSemanticIrCfgCatchBlock = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    cs->preSemanticIrCfgFinallyPlan = ZR_NULL;
    (void)ZrParser_SemanticIr_AddRegion(
            &cs->preSemanticIr,
            ZR_SEMANTIC_REGION_ID_INVALID,
            ZR_SEMANTIC_ESCAPE_FUNCTION,
            emptyRange);
}

void compiler_semantic_ir_reset(SZrCompilerState *cs) {
    if (cs == ZR_NULL || cs->state == ZR_NULL) {
        return;
    }
    compiler_semantic_ir_free(cs);
    compiler_semantic_ir_init(cs);
}

void compiler_semantic_ir_free(SZrCompilerState *cs) {
    if (cs == ZR_NULL || cs->state == ZR_NULL ||
        !cs->preSemanticIrInitialized) {
        return;
    }
    ZrParser_SemanticIrFunction_Free(cs->state, &cs->preSemanticIr);
    ZrCore_Array_Free(cs->state, &cs->preSemanticIrSlots);
    ZrCore_Array_Free(cs->state, &cs->preSemanticIrReceiverLoanIds);
    cs->preSemanticIrInitialized = ZR_FALSE;
    cs->preSemanticIrValidated = ZR_FALSE;
    cs->preSemanticIrCfgActive = ZR_FALSE;
    cs->preSemanticIrCfgStartupSuppressed = ZR_FALSE;
    cs->preSemanticIrCfgStartupBlocked = ZR_FALSE;
    cs->preSemanticIrCfgTerminated = ZR_FALSE;
    cs->preSemanticIrCfgAbruptIsLocal = ZR_FALSE;
    cs->preSemanticIrCfgCatchUsed = ZR_FALSE;
    cs->preSemanticIrCfgCatchBlock = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    cs->preSemanticIrCfgFinallyPlan = ZR_NULL;
}

TZrBool compiler_semantic_ir_isolation_begin(
        SZrCompilerState *cs,
        SZrCompilerSemanticIrIsolation *isolation) {
    if (cs == ZR_NULL || cs->state == ZR_NULL || isolation == ZR_NULL ||
        !cs->preSemanticIrInitialized) {
        return ZR_FALSE;
    }

    memset(isolation, 0, sizeof(*isolation));
    isolation->function = cs->preSemanticIr;
    isolation->slots = cs->preSemanticIrSlots;
    isolation->receiverLoanIds = cs->preSemanticIrReceiverLoanIds;
    isolation->initialized = cs->preSemanticIrInitialized;
    isolation->validated = cs->preSemanticIrValidated;
    isolation->cfgActive = cs->preSemanticIrCfgActive;
    isolation->cfgStartupSuppressed =
            cs->preSemanticIrCfgStartupSuppressed;
    isolation->cfgStartupBlocked = cs->preSemanticIrCfgStartupBlocked;
    isolation->cfgTerminated = cs->preSemanticIrCfgTerminated;
    isolation->cfgAbruptIsLocal = cs->preSemanticIrCfgAbruptIsLocal;
    isolation->cfgCatchUsed = cs->preSemanticIrCfgCatchUsed;
    isolation->cfgBlock = cs->preSemanticIrCfgBlock;
    isolation->cfgStart = cs->preSemanticIrCfgStart;
    isolation->cfgCatchBlock = cs->preSemanticIrCfgCatchBlock;
    isolation->cfgFinallyPlan = cs->preSemanticIrCfgFinallyPlan;
    isolation->isActive = ZR_TRUE;

    compiler_semantic_ir_init(cs);
    return cs->preSemanticIrInitialized;
}

void compiler_semantic_ir_isolation_end(
        SZrCompilerState *cs,
        SZrCompilerSemanticIrIsolation *isolation) {
    if (cs == ZR_NULL || isolation == ZR_NULL || !isolation->isActive) {
        return;
    }

    compiler_semantic_ir_free(cs);
    cs->preSemanticIr = isolation->function;
    cs->preSemanticIrSlots = isolation->slots;
    cs->preSemanticIrReceiverLoanIds = isolation->receiverLoanIds;
    cs->preSemanticIrInitialized = isolation->initialized;
    cs->preSemanticIrValidated = isolation->validated;
    cs->preSemanticIrCfgActive = isolation->cfgActive;
    cs->preSemanticIrCfgStartupSuppressed =
            isolation->cfgStartupSuppressed;
    cs->preSemanticIrCfgStartupBlocked = isolation->cfgStartupBlocked;
    cs->preSemanticIrCfgTerminated = isolation->cfgTerminated;
    cs->preSemanticIrCfgAbruptIsLocal = isolation->cfgAbruptIsLocal;
    cs->preSemanticIrCfgCatchUsed = isolation->cfgCatchUsed;
    cs->preSemanticIrCfgBlock = isolation->cfgBlock;
    cs->preSemanticIrCfgStart = isolation->cfgStart;
    cs->preSemanticIrCfgCatchBlock = isolation->cfgCatchBlock;
    cs->preSemanticIrCfgFinallyPlan = isolation->cfgFinallyPlan;
    memset(isolation, 0, sizeof(*isolation));
}

const SZrSemanticIrFunction *ZrParser_Compiler_PreSemanticIr(
        const SZrCompilerState *cs) {
    if (cs == ZR_NULL || !cs->preSemanticIrInitialized) {
        return ZR_NULL;
    }
    return &cs->preSemanticIr;
}

TZrBool ZrParser_Compiler_PreSemanticIrIsValidated(
        const SZrCompilerState *cs) {
    return (TZrBool)(cs != ZR_NULL && cs->preSemanticIrInitialized &&
                     cs->preSemanticIrValidated);
}

TZrBool ZrParser_Compiler_ValidatePreSemanticIr(SZrCompilerState *cs) {
    SZrSemanticFlowResult flowResult;
    TZrBool analyzed;
    TZrBool hasTrackedLoanConflict = ZR_FALSE;

    if (cs == ZR_NULL || !cs->preSemanticIrInitialized) {
        return ZR_FALSE;
    }
    cs->preSemanticIrValidated = ZR_FALSE;
    if (!cs->preSemanticIrCfgActive &&
        (!ZrParser_SemanticIr_ResolveValueFacts(
                 &cs->preSemanticIr, cs->semanticContext) ||
         !ZrParser_SemanticIr_Validate(&cs->preSemanticIr))) {
        return ZR_FALSE;
    }

    if (!compiler_semantic_cfg_finalize(cs) ||
        !ZrParser_SemanticIr_ResolveValueFacts(
                &cs->preSemanticIr, cs->semanticContext) ||
        !ZrParser_SemanticIr_Validate(&cs->preSemanticIr) ||
        !compiler_semantic_compare_validate(cs)) {
        return ZR_FALSE;
    }

    ZrParser_SemanticFlowResult_Init(cs->state, &flowResult);
    analyzed = ZrParser_SemanticFlow_Analyze(
            cs->state,
            &cs->preSemanticIr,
            &cs->preSemanticIr.cfg,
            &flowResult);
    if (analyzed) {
        for (TZrSize index = 0U;
             index < flowResult.diagnostics.length;
             index++) {
            const SZrSemanticFlowDiagnostic *diagnostic =
                    (const SZrSemanticFlowDiagnostic *)ZrCore_Array_Get(
                            &flowResult.diagnostics, index);
            const SZrSemanticIrInstruction *instruction;
            TZrBool receiverLoanConflict;
            TZrBool contiguousSourceLoanConflict;

            if (diagnostic == ZR_NULL ||
                diagnostic->kind != ZR_SEMANTIC_FLOW_LOAN_CONFLICT) {
                continue;
            }
            instruction = diagnostic->instructionId ==
                                  ZR_SEMANTIC_INSTRUCTION_ID_INVALID
                                  ? ZR_NULL
                                  : ZrParser_SemanticIr_InstructionAt(
                                            &cs->preSemanticIr,
                                            (TZrSize)diagnostic->instructionId - 1U);
            receiverLoanConflict =
                    (TZrBool)(compiler_semantic_ir_is_receiver_loan(
                                      cs, diagnostic->relatedLoanId) ||
                              (instruction != ZR_NULL &&
                               compiler_semantic_ir_is_receiver_loan(
                                       cs, instruction->loanId)));
            contiguousSourceLoanConflict =
                    (TZrBool)(compiler_semantic_ir_is_contiguous_view_source_loan(
                                      cs, diagnostic->relatedLoanId) ||
                              (instruction != ZR_NULL &&
                               compiler_semantic_ir_is_contiguous_view_source_loan(
                                       cs, instruction->loanId)));
            if (!receiverLoanConflict && !contiguousSourceLoanConflict) {
                continue;
            }
            hasTrackedLoanConflict = ZR_TRUE;
            ZrParser_Compiler_Error(
                    cs,
                    contiguousSourceLoanConflict
                            ? "Active contiguous view prevents source move or drop"
                            : "Receiver borrow conflicts during argument evaluation",
                    diagnostic->sourceRange);
            break;
        }
    }
    cs->preSemanticIrValidated =
            (TZrBool)(analyzed && !hasTrackedLoanConflict);
    ZrParser_SemanticFlowResult_Free(cs->state, &flowResult);
    return cs->preSemanticIrValidated;
}

TZrBool compiler_semantic_ir_register_local(SZrCompilerState *cs,
                                             SZrString *name,
                                             SZrSyntaxContext syntaxContext,
                                             TZrUInt32 stackSlot,
                                             SZrFileRange sourceRange,
                                             TZrBool initialized) {
    const SZrTypeBinding *binding;
    SZrCompilerSemanticIrSlot slot;
    SZrParserPlaceBase base;
    SZrSemanticIrInstructionSpec spec;
    const SZrCompilerSemanticIrSlot *priorSlot;
    const SZrParserPlace *priorPlace = ZR_NULL;
    TZrValueId priorTemporaryValueId = ZR_VALUE_ID_INVALID;
    TZrValueId reusableInitializerValueId = ZR_VALUE_ID_INVALID;
    TZrTypeId localTypeId;
    SZrSemanticContiguousViewFact priorViewFact;
    const SZrSemanticContiguousViewFact *priorViewFactRef;
    TZrBool hasPriorViewFact;

    if (cs == ZR_NULL || name == ZR_NULL || cs->typeEnv == ZR_NULL ||
        stackSlot == ZR_PARSER_SLOT_NONE || !cs->preSemanticIrInitialized) {
        return ZR_FALSE;
    }
    if (cs->preSemanticIrCfgTerminated) {
        return ZR_TRUE;
    }
    binding = ZrParser_TypeEnvironment_FindVariableBindingWithContext(
            cs->typeEnv, name, syntaxContext);
    if (binding == ZR_NULL || binding->symbolId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }
    priorSlot = compiler_semantic_ir_find_slot(cs, stackSlot);
    if (priorSlot != ZR_NULL &&
        priorSlot->placeId != ZR_PLACE_ID_INVALID &&
        priorSlot->valueId != ZR_VALUE_ID_INVALID) {
        priorPlace = ZrParser_PlaceGraph_Get(
                &cs->preSemanticIr.places, priorSlot->placeId);
        if (priorPlace != ZR_NULL &&
            priorPlace->base.kind == ZR_PARSER_PLACE_BASE_TEMPORARY) {
            priorTemporaryValueId = priorSlot->valueId;
        }
    }
    localTypeId = binding->typeId;
    if (localTypeId != ZR_SEMANTIC_ID_INVALID &&
        compiler_stack_slot_is_reference_parameter(cs, stackSlot)) {
        localTypeId = ZrParser_CanonicalType_InternRef(
                cs->semanticContext, localTypeId, ZR_CANONICAL_REF_WRITABLE);
    }
    if (localTypeId == ZR_SEMANTIC_ID_INVALID &&
        priorTemporaryValueId != ZR_VALUE_ID_INVALID) {
        const SZrSemanticIrValue *sourceValue = ZrParser_SemanticIr_Value(
                &cs->preSemanticIr, priorTemporaryValueId);
        if (sourceValue != ZR_NULL) localTypeId = sourceValue->typeId;
    }
    if (localTypeId == ZR_SEMANTIC_ID_INVALID) {
        /* The declaration remains visible to the legacy compiler, but no
         * executable SemanticIR local can be formed without a source type. */
        return ZR_TRUE;
    }
    if (initialized) {
        reusableInitializerValueId = compiler_semantic_scalar_result_initializer_value(
                cs, priorSlot, localTypeId);
    }
    priorViewFactRef = compiler_semantic_ir_contiguous_view_fact_for_slot(
            cs, stackSlot, sourceRange);
    hasPriorViewFact = (TZrBool)(priorViewFactRef != ZR_NULL);
    if (hasPriorViewFact) {
        priorViewFact = *priorViewFactRef;
    }

    memset(&slot, 0, sizeof(slot));
    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_LOCAL;
    base.identity = stackSlot;
    slot.stackSlot = stackSlot;
    slot.typeId = localTypeId;
    slot.symbolId = binding->symbolId;
    slot.placeId = ZrParser_SemanticIr_AddLocal(
            &cs->preSemanticIr,
            slot.symbolId,
            &base,
            slot.typeId,
            sourceRange,
            ZR_FALSE);
    if (slot.placeId == ZR_PLACE_ID_INVALID) {
        return ZR_FALSE;
    }
    if (compiler_semantic_ir_type_is_scalar(cs, slot.typeId) &&
        !ZrParser_SemanticIr_SetLocalScalar(
                &cs->preSemanticIr, slot.placeId, ZR_TRUE)) {
        return ZR_FALSE;
    }
    ZrCore_Array_Push(cs->state, &cs->preSemanticIrSlots, &slot);

    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_PLACE_BASE;
    spec.typeId = slot.typeId;
    spec.placeId = slot.placeId;
    spec.symbolId = slot.symbolId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_FALSE;
    }
    if (!initialized) {
        return ZR_TRUE;
    }

    slot.valueId = reusableInitializerValueId != ZR_VALUE_ID_INVALID
            ? reusableInitializerValueId
            : ZrParser_SemanticIr_AddValue(
                      &cs->preSemanticIr, slot.typeId, sourceRange);
    if (slot.valueId == ZR_VALUE_ID_INVALID) {
        return ZR_FALSE;
    }
    *(SZrCompilerSemanticIrSlot *)ZrCore_Array_Get(
            &cs->preSemanticIrSlots, cs->preSemanticIrSlots.length - 1U) = slot;
    if (priorTemporaryValueId != ZR_VALUE_ID_INVALID &&
        reusableInitializerValueId == ZR_VALUE_ID_INVALID) {
        const SZrSemanticIrValue *priorValue = ZrParser_SemanticIr_Value(
                &cs->preSemanticIr, priorTemporaryValueId);
        memset(&spec, 0, sizeof(spec));
        spec.opcode = ZR_SEMANTIC_IR_CONVERT;
        spec.typeId = slot.typeId;
        if (priorValue != ZR_NULL &&
            compiler_semantic_ir_numeric_type_token(cs, priorValue->typeId) != 0u)
            spec.scalarConversionTypeToken =
                    compiler_semantic_ir_numeric_type_token(cs, slot.typeId);
        spec.valueId = priorTemporaryValueId;
        spec.resultValueId = slot.valueId;
        spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
        spec.sourceRange = sourceRange;
        if (!compiler_semantic_ir_emit(cs, &spec)) {
            return ZR_FALSE;
        }
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_INITIALIZE;
    spec.typeId = slot.typeId;
    spec.placeId = slot.placeId;
    spec.valueId = slot.valueId;
    spec.symbolId = slot.symbolId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_FALSE;
    }
    if (hasPriorViewFact) {
        priorViewFact.factId = ZR_SEMANTIC_CONTIGUOUS_VIEW_FACT_ID_INVALID;
        priorViewFact.viewPlaceId = slot.placeId;
        priorViewFact.viewValueId = slot.valueId;
        priorViewFact.sourceRange = sourceRange;
        if (ZrParser_SemanticIr_AddContiguousViewFact(
                    &cs->preSemanticIr, &priorViewFact) ==
            ZR_SEMANTIC_CONTIGUOUS_VIEW_FACT_ID_INVALID) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

static TZrBool compiler_semantic_ir_emit_load(SZrCompilerState *cs,
                                              TZrUInt32 stackSlot,
                                              SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot *slot =
            compiler_semantic_ir_materialize_slot(cs, stackSlot, sourceRange);
    SZrSemanticIrInstructionSpec spec;
    TZrValueId resultValueId;

    if (slot == ZR_NULL) {
        return ZR_FALSE;
    }
    resultValueId = ZrParser_SemanticIr_AddValue(
            &cs->preSemanticIr, slot->typeId, sourceRange);
    if (resultValueId == ZR_VALUE_ID_INVALID) {
        return ZR_FALSE;
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_LOAD;
    spec.typeId = slot->typeId;
    spec.placeId = slot->placeId;
    spec.resultValueId = resultValueId;
    spec.symbolId = slot->symbolId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    return compiler_semantic_ir_emit(cs, &spec);
}

static TZrBool compiler_semantic_ir_emit_store(SZrCompilerState *cs,
                                               TZrUInt32 stackSlot,
                                               TZrUInt32 valueSlot,
                                               SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot destination, source;
    SZrCompilerSemanticIrSlot *slot;
    SZrSemanticIrInstructionSpec spec;
    TZrValueId storedValueId;

    if (valueSlot == ZR_PARSER_SLOT_NONE ||
        !compiler_semantic_ir_materialize_slot_snapshot(
                cs, stackSlot, sourceRange, &destination) ||
        !compiler_semantic_ir_materialize_slot_snapshot(
                cs, valueSlot, sourceRange, &source) ||
        source.valueId == ZR_VALUE_ID_INVALID) {
        return ZR_FALSE;
    }
    slot = compiler_semantic_ir_find_slot(cs, stackSlot);
    if (slot == ZR_NULL) {
        return ZR_FALSE;
    }
    storedValueId = source.valueId;
    if (source.typeId != destination.typeId &&
        compiler_semantic_ir_numeric_type_token(cs, source.typeId) != 0u &&
        compiler_semantic_ir_numeric_type_token(cs, destination.typeId) != 0u) {
        storedValueId = ZrParser_SemanticIr_AddValue(
                &cs->preSemanticIr, destination.typeId, sourceRange);
        if (storedValueId == ZR_VALUE_ID_INVALID) return ZR_FALSE;
        memset(&spec, 0, sizeof(spec));
        spec.opcode = ZR_SEMANTIC_IR_CONVERT;
        spec.typeId = destination.typeId;
        spec.scalarConversionTypeToken =
                compiler_semantic_ir_numeric_type_token(cs, destination.typeId);
        spec.valueId = source.valueId;
        spec.resultValueId = storedValueId;
        spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
        spec.sourceRange = sourceRange;
        if (!compiler_semantic_ir_emit(cs, &spec)) return ZR_FALSE;
    }
    slot->valueId = storedValueId;
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_STORE;
    spec.typeId = destination.typeId;
    spec.placeId = destination.placeId;
    spec.valueId = storedValueId;
    spec.symbolId = destination.symbolId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    return compiler_semantic_ir_emit(cs, &spec);
}

static TZrBool compiler_semantic_ir_emit_ownership(
        SZrCompilerState *cs,
        EZrOwnershipBuiltinKind builtinKind,
        TZrUInt32 sourceSlot,
        TZrTypeId sourceTypeId,
        TZrTypeId resultTypeId,
        TZrBool sourceIsFresh,
        SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot *slot;
    SZrSemanticIrInstructionSpec spec;
    TZrValueId sourceValueId;
    TZrValueId resultValueId = ZR_VALUE_ID_INVALID;

    if (cs == ZR_NULL || sourceTypeId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }
    slot = compiler_semantic_ir_find_slot(cs, sourceSlot);
    /* A freshly constructed runtime value can reuse a stack slot last seen
     * while compiling a nested callable.  Publish a new typed binding for
     * that slot instead of attaching ownership to the stale value. */
    if (slot == ZR_NULL ||
        (sourceIsFresh &&
         (slot->typeId != sourceTypeId ||
          slot->valueId == ZR_VALUE_ID_INVALID))) {
        sourceValueId = ZrParser_SemanticIr_AddValue(
                &cs->preSemanticIr, sourceTypeId, sourceRange);
        if (sourceValueId == ZR_VALUE_ID_INVALID) {
            return ZR_FALSE;
        }
        slot = compiler_semantic_ir_add_temporary_slot(
                cs, sourceSlot, sourceRange, sourceValueId);
    }
    if (slot == ZR_NULL || slot->typeId != sourceTypeId ||
        slot->valueId == ZR_VALUE_ID_INVALID) {
        return ZR_FALSE;
    }

    memset(&spec, 0, sizeof(spec));
    spec.typeId = sourceTypeId;
    spec.placeId = slot->placeId;
    spec.valueId = slot->valueId;
    spec.symbolId = slot->symbolId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    switch (builtinKind) {
        case ZR_OWNERSHIP_BUILTIN_KIND_DROP:
            spec.opcode = ZR_SEMANTIC_IR_DROP;
            slot->valueId = ZR_VALUE_ID_INVALID;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_BORROW:
            if (resultTypeId == ZR_SEMANTIC_ID_INVALID) {
                return ZR_FALSE;
            }
            spec.opcode = ZR_SEMANTIC_IR_BORROW_SHARED;
            resultValueId = ZrParser_SemanticIr_AddValue(
                    &cs->preSemanticIr, resultTypeId, sourceRange);
            spec.typeId = resultTypeId;
            spec.resultValueId = resultValueId;
            spec.regionId = 1U;
            spec.loanId = ZrParser_SemanticIr_AddLoan(
                    &cs->preSemanticIr,
                    slot->placeId,
                    ZR_SEMANTIC_LOAN_SHARED,
                    spec.regionId,
                    sourceRange,
                    sourceRange,
                    resultValueId);
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_LOAN:
            if (resultTypeId == ZR_SEMANTIC_ID_INVALID) {
                return ZR_FALSE;
            }
            spec.opcode = ZR_SEMANTIC_IR_BORROW_MUT;
            resultValueId = ZrParser_SemanticIr_AddValue(
                    &cs->preSemanticIr, resultTypeId, sourceRange);
            spec.typeId = resultTypeId;
            spec.resultValueId = resultValueId;
            spec.regionId = 1U;
            spec.loanId = ZrParser_SemanticIr_AddLoan(
                    &cs->preSemanticIr,
                    slot->placeId,
                    ZR_SEMANTIC_LOAN_MUTABLE,
                    spec.regionId,
                    sourceRange,
                    sourceRange,
                    resultValueId);
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_UNIQUE:
            if (resultTypeId == ZR_SEMANTIC_ID_INVALID) {
                return ZR_FALSE;
            }
            if (compiler_semantic_ir_slot_is_unique_owner(cs, slot)) {
                spec.opcode = ZR_SEMANTIC_IR_MOVE;
                slot->valueId = ZR_VALUE_ID_INVALID;
            } else {
                spec.opcode = ZR_SEMANTIC_IR_OWN_CONSTRUCT;
                spec.ownershipOperation = ZR_SEMANTIC_OWNERSHIP_UNIQUE;
            }
            resultValueId = ZrParser_SemanticIr_AddValue(
                    &cs->preSemanticIr, resultTypeId, sourceRange);
            spec.typeId = resultTypeId;
            spec.resultValueId = resultValueId;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_SHARE:
            if (resultTypeId == ZR_SEMANTIC_ID_INVALID) {
                return ZR_FALSE;
            }
            spec.opcode = ZR_SEMANTIC_IR_OWN_CONSTRUCT;
            spec.ownershipOperation = ZR_SEMANTIC_OWNERSHIP_SHARE;
            resultValueId = ZrParser_SemanticIr_AddValue(
                    &cs->preSemanticIr, resultTypeId, sourceRange);
            spec.typeId = resultTypeId;
            spec.resultValueId = resultValueId;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_DEGRADE:
            if (resultTypeId == ZR_SEMANTIC_ID_INVALID) {
                return ZR_FALSE;
            }
            spec.opcode = ZR_SEMANTIC_IR_OWN_CONSTRUCT;
            spec.ownershipOperation = ZR_SEMANTIC_OWNERSHIP_DEGRADE;
            resultValueId = ZrParser_SemanticIr_AddValue(
                    &cs->preSemanticIr, resultTypeId, sourceRange);
            spec.typeId = resultTypeId;
            spec.resultValueId = resultValueId;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_WAKE:
            if (resultTypeId == ZR_SEMANTIC_ID_INVALID) {
                return ZR_FALSE;
            }
            spec.opcode = ZR_SEMANTIC_IR_OWN_CONSTRUCT;
            spec.ownershipOperation = ZR_SEMANTIC_OWNERSHIP_WAKE;
            resultValueId = ZrParser_SemanticIr_AddValue(
                    &cs->preSemanticIr, resultTypeId, sourceRange);
            spec.typeId = resultTypeId;
            spec.resultValueId = resultValueId;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_INTO_GC:
            if (resultTypeId == ZR_SEMANTIC_ID_INVALID) {
                return ZR_FALSE;
            }
            spec.opcode = ZR_SEMANTIC_IR_OWN_CONSTRUCT;
            spec.ownershipOperation = ZR_SEMANTIC_OWNERSHIP_INTO_GC_BOX;
            resultValueId = ZrParser_SemanticIr_AddValue(
                    &cs->preSemanticIr, resultTypeId, sourceRange);
            spec.typeId = resultTypeId;
            spec.resultValueId = resultValueId;
            slot->valueId = ZR_VALUE_ID_INVALID;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_NONE:
        case ZR_OWNERSHIP_BUILTIN_KIND_RETURN_LOAN:
        default:
            return ZR_FALSE;
    }
    if (((spec.opcode == ZR_SEMANTIC_IR_MOVE ||
          spec.opcode == ZR_SEMANTIC_IR_BORROW_SHARED ||
          spec.opcode == ZR_SEMANTIC_IR_BORROW_MUT ||
          spec.opcode == ZR_SEMANTIC_IR_OWN_CONSTRUCT) &&
         resultValueId == ZR_VALUE_ID_INVALID) ||
        ((spec.opcode == ZR_SEMANTIC_IR_BORROW_SHARED ||
          spec.opcode == ZR_SEMANTIC_IR_BORROW_MUT) &&
         spec.loanId == ZR_SEMANTIC_LOAN_ID_INVALID)) {
        return ZR_FALSE;
    }
    return compiler_semantic_ir_emit(cs, &spec);
}

static TZrBool compiler_semantic_ir_has_untyped_local_legacy_fallback(
        const SZrCompilerState *cs, TZrUInt32 stackSlot) {
    TZrSize index;
    if (cs == ZR_NULL ||
        (cs->currentFunctionNode == ZR_NULL &&
         (cs->scriptAst == ZR_NULL || cs->scriptAst->type != ZR_AST_SCRIPT)) ||
        cs->preSemanticIrCfgActive || cs->typeEnv == ZR_NULL ||
        !cs->localVars.isValid) return ZR_FALSE;
    for (index = cs->localVars.length; index > 0U; --index) {
        const SZrFunctionLocalVariable *local =
                (const SZrFunctionLocalVariable *)ZrCore_Array_Get(
                        (SZrArray *)&cs->localVars, index - 1U);
        const SZrTypeBinding *binding;
        const SZrCompilerBindingIdentity *identity;
        if (local == ZR_NULL || local->stackSlot != stackSlot ||
            local->name == ZR_NULL) continue;
        if (index > cs->localBindingIdentities.length) return ZR_FALSE;
        identity = (const SZrCompilerBindingIdentity *)ZrCore_Array_Get(
                (SZrArray *)&cs->localBindingIdentities, index - 1U);
        if (identity == ZR_NULL) return ZR_FALSE;
        binding = ZrParser_TypeEnvironment_FindVariableBindingWithContext(
                cs->typeEnv, local->name, identity->syntaxContext);
        return (TZrBool)(binding != ZR_NULL &&
                binding->symbolId != ZR_SEMANTIC_ID_INVALID &&
                binding->typeId == ZR_SEMANTIC_ID_INVALID);
    }
    return ZR_FALSE;
}

TZrBool compiler_semantic_ir_lower_load(SZrCompilerState *cs,
                                        TZrUInt32 stackSlot,
                                        TZrUInt32 resultSlot,
                                        SZrFileRange sourceRange) {
    const SZrSemanticIrInstruction *instruction;
    const SZrCompilerSemanticIrSlot *sourceSlot;
    EZrInstructionCode opcode;
    TZrTypeId typeId;
    TZrPlaceId sourcePlaceId;
    TZrValueId resultValueId;
    EZrCompilerSemanticScalarResult binding;

    if (compiler_stack_slot_is_reference_parameter(cs, stackSlot)) {
        return compiler_property_reference_load(cs, stackSlot, resultSlot, sourceRange);
    }
    if (cs != ZR_NULL && cs->preSemanticIrCfgTerminated) {
        emit_instruction(
                cs,
                create_instruction_1(
                        ZR_INSTRUCTION_ENUM(GET_STACK),
                        (TZrUInt16)resultSlot,
                        (TZrInt32)stackSlot));
        return ZR_TRUE;
    }
    if (compiler_semantic_ir_find_slot(cs, stackSlot) == ZR_NULL &&
        compiler_semantic_ir_has_untyped_local_legacy_fallback(cs, stackSlot)) {
        /* No canonical type means no SemanticIR slot; retain the legacy read. */
        emit_instruction(
                cs,
                create_instruction_1(
                        ZR_INSTRUCTION_ENUM(GET_STACK),
                        (TZrUInt16)resultSlot,
                        (TZrInt32)stackSlot));
        return ZR_TRUE;
    }
    if (!compiler_semantic_ir_emit_load(cs, stackSlot, sourceRange)) {
        return ZR_FALSE;
    }
    instruction = compiler_semantic_ir_last_instruction(cs);
    opcode = compiler_semantic_ir_exec_opcode(instruction);
    if (opcode != ZR_INSTRUCTION_ENUM(GET_STACK)) {
        return ZR_FALSE;
    }
    sourceSlot = compiler_semantic_ir_find_slot(cs, stackSlot);
    if (sourceSlot == ZR_NULL) {
        return ZR_FALSE;
    }
    /* Keep IDs, rather than array pointers, across result binding. */
    typeId = sourceSlot->typeId;
    sourcePlaceId = instruction->placeId;
    resultValueId = instruction->resultValueId;
    binding = compiler_semantic_scalar_result_bind_load(
            cs, stackSlot, resultSlot, typeId, sourcePlaceId,
            resultValueId, sourceRange);
    if (binding == ZR_COMPILER_SEMANTIC_SCALAR_RESULT_FAILED) {
        return ZR_FALSE;
    }
    if (binding == ZR_COMPILER_SEMANTIC_SCALAR_RESULT_NOT_APPLICABLE &&
        compiler_semantic_ir_add_temporary_slot(
                cs, resultSlot, sourceRange, resultValueId) == ZR_NULL) {
        return ZR_FALSE;
    }
    if (!compiler_semantic_ir_propagate_contiguous_view(
                cs,
                resultSlot,
                stackSlot,
                sourceRange)) {
        return ZR_FALSE;
    }
    emit_instruction(
            cs,
            create_instruction_1(
                    opcode,
                    (TZrUInt16)resultSlot,
                    (TZrInt32)stackSlot));
    return ZR_TRUE;
}

TZrBool compiler_semantic_ir_lower_literal(SZrCompilerState *cs,
                                           TZrUInt32 resultSlot,
                                           TZrUInt32 constantPoolIndex,
                                           EZrValueType valueType,
                                           SZrFileRange sourceRange) {
    SZrSemanticIrInstructionSpec spec;
    const SZrSemanticIrInstruction *instruction;
    SZrInferredType literalType;
    TZrTypeId typeId;
    TZrValueId valueId;
    EZrInstructionCode opcode;
    SZrCompilerSemanticIrSlot *literalSlot;
    TZrPlaceId literalPlaceId = ZR_PLACE_ID_INVALID;
    EZrCompilerSemanticScalarResult binding;

    if (cs == ZR_NULL || cs->semanticContext == ZR_NULL ||
        !cs->preSemanticIrInitialized ||
        resultSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }
    if (cs->preSemanticIrCfgTerminated) {
        emit_instruction(
                cs,
                create_instruction_1(
                        ZR_INSTRUCTION_ENUM(GET_CONSTANT),
                        (TZrUInt16)resultSlot,
                        (TZrInt32)constantPoolIndex));
        return ZR_TRUE;
    }
    ZrParser_InferredType_Init(cs->state, &literalType, valueType);
    typeId = ZrParser_Semantic_RegisterInferredType(
            cs->semanticContext, &literalType,
            ZR_SEMANTIC_TYPE_KIND_UNKNOWN, ZR_NULL, ZR_NULL);
    ZrParser_InferredType_Free(cs->state, &literalType);
    if (typeId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }
    valueId = ZrParser_SemanticIr_AddValue(
            &cs->preSemanticIr, typeId, sourceRange);
    if (valueId == ZR_VALUE_ID_INVALID) {
        return ZR_FALSE;
    }
    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_CONSTANT;
    spec.typeId = typeId;
    spec.resultValueId = valueId;
    spec.constantPoolIndex = constantPoolIndex;
    spec.hasConstantPoolIndex = ZR_TRUE;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        return ZR_FALSE;
    }
    instruction = compiler_semantic_ir_last_instruction(cs);
    opcode = compiler_semantic_ir_exec_opcode(instruction);
    if (opcode != ZR_INSTRUCTION_ENUM(GET_CONSTANT)) {
        return ZR_FALSE;
    }
    binding = compiler_semantic_scalar_result_bind_literal(
            cs, resultSlot, typeId, valueId, constantPoolIndex, valueType, sourceRange);
    if (binding == ZR_COMPILER_SEMANTIC_SCALAR_RESULT_FAILED) {
        return ZR_FALSE;
    }
    if (binding == ZR_COMPILER_SEMANTIC_SCALAR_RESULT_NOT_APPLICABLE) {
        literalSlot = compiler_semantic_ir_add_temporary_slot(
                cs, resultSlot, sourceRange, valueId);
        if (literalSlot == ZR_NULL) {
            return ZR_FALSE;
        }
        literalPlaceId = literalSlot->placeId;
    }
    emit_instruction(cs, create_instruction_1(
            opcode, (TZrUInt16)resultSlot, (TZrInt32)constantPoolIndex));
    /* Proof metadata is optional. Unsupported or unrecordable literals keep
     * their ordinary memory-backed PLACE_BASE/INITIALIZE representation. */
    if (binding == ZR_COMPILER_SEMANTIC_SCALAR_RESULT_NOT_APPLICABLE) {
        (void)compiler_semantic_ir_record_literal_scalar_scratch_proof(
                cs, literalPlaceId, valueId, valueType);
    }
    return ZR_TRUE;
}

static EZrSemanticIrOpcode compiler_semantic_ir_binary_opcode(
        EZrInstructionCode opcode) {
    switch (opcode) {
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED):
        case ZR_INSTRUCTION_ENUM(ADD_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(ADD_FLOAT):
            return ZR_SEMANTIC_IR_ADD;
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED):
        case ZR_INSTRUCTION_ENUM(SUB_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(SUB_FLOAT):
            return ZR_SEMANTIC_IR_SUB;
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED):
        case ZR_INSTRUCTION_ENUM(MUL_UNSIGNED):
        case ZR_INSTRUCTION_ENUM(MUL_FLOAT):
            return ZR_SEMANTIC_IR_MUL;
        default:
            return ZR_SEMANTIC_IR_INVALID;
    }
}

TZrBool compiler_semantic_ir_lower_binary(
        SZrCompilerState *cs,
        EZrInstructionCode opcode,
        TZrUInt32 leftSlot,
        TZrUInt32 rightSlot,
        TZrUInt32 resultSlot,
        const SZrInferredType *resultType,
        SZrFileRange sourceRange) {
    EZrSemanticIrOpcode semanticOpcode;
    const SZrCompilerSemanticIrSlot *left;
    const SZrCompilerSemanticIrSlot *right;
    SZrSemanticIrInstructionSpec spec;
    TZrTypeId resultTypeId;
    TZrValueId resultValueId;
    TZrValueId operands[2];
    const SZrSemanticIrValue *leftValue;
    const SZrSemanticIrValue *rightValue;

    if (cs == ZR_NULL || cs->semanticContext == ZR_NULL ||
        resultType == ZR_NULL || resultSlot == ZR_PARSER_SLOT_NONE ||
        leftSlot == ZR_PARSER_SLOT_NONE || rightSlot == ZR_PARSER_SLOT_NONE ||
        cs->preSemanticIrCfgTerminated) {
        return ZR_FALSE;
    }
    semanticOpcode = compiler_semantic_ir_binary_opcode(opcode);
    if (semanticOpcode == ZR_SEMANTIC_IR_INVALID) return ZR_FALSE;
    left = compiler_semantic_ir_find_slot(cs, leftSlot);
    right = compiler_semantic_ir_find_slot(cs, rightSlot);
    if (left == ZR_NULL || right == ZR_NULL ||
        left->valueId == ZR_VALUE_ID_INVALID ||
        right->valueId == ZR_VALUE_ID_INVALID) return ZR_FALSE;
    leftValue = ZrParser_SemanticIr_Value(&cs->preSemanticIr, left->valueId);
    rightValue = ZrParser_SemanticIr_Value(&cs->preSemanticIr, right->valueId);
    if (leftValue == ZR_NULL || rightValue == ZR_NULL ||
        leftValue->typeId != rightValue->typeId) return ZR_FALSE;
    resultTypeId = ZrParser_Semantic_RegisterInferredType(
            cs->semanticContext, resultType, ZR_SEMANTIC_TYPE_KIND_UNKNOWN,
            ZR_NULL, ZR_NULL);
    if (resultTypeId == ZR_SEMANTIC_ID_INVALID ||
        resultTypeId != leftValue->typeId) return ZR_FALSE;
    resultValueId = ZrParser_SemanticIr_AddValue(
            &cs->preSemanticIr, resultTypeId, sourceRange);
    if (resultValueId == ZR_VALUE_ID_INVALID) return ZR_FALSE;
    operands[0] = left->valueId;
    operands[1] = right->valueId;
    if (!compiler_semantic_ir_bind_result_value(
                cs, resultSlot, resultTypeId, resultValueId, sourceRange))
        return ZR_FALSE;
    memset(&spec, 0, sizeof(spec));
    spec.opcode = semanticOpcode;
    spec.typeId = resultTypeId;
    spec.resultValueId = resultValueId;
    spec.operands = operands;
    spec.operandCount = ZR_ARRAY_COUNT(operands);
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) return ZR_FALSE;
    emit_instruction(cs, create_instruction_2(
            opcode, (TZrUInt16)resultSlot,
            (TZrUInt16)leftSlot, (TZrUInt16)rightSlot));
    return ZR_TRUE;
}

TZrBool compiler_semantic_ir_transfer_expression_result(
        SZrCompilerState *cs,
        TZrUInt32 sourceSlot,
        TZrUInt32 destinationSlot,
        SZrFileRange sourceRange) {
    const SZrCompilerSemanticIrSlot *source;
    const SZrCompilerSemanticIrSlot *destination;
    const SZrParserPlace *destinationPlace;
    TZrValueId valueId;
    EZrCompilerSemanticScalarResult binding;

    if (cs == ZR_NULL) {
        return ZR_FALSE;
    }
    if (cs->preSemanticIrCfgTerminated) {
        return ZR_TRUE;
    }
    if (sourceSlot == destinationSlot ||
        sourceSlot == ZR_PARSER_SLOT_NONE ||
        destinationSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_TRUE;
    }
    source = compiler_semantic_ir_find_slot(cs, sourceSlot);
    if (source == ZR_NULL || source->valueId == ZR_VALUE_ID_INVALID) {
        /* Copying an unrecorded call result also replaces the destination's
         * previous temporary. Places still awaiting a value are untouched. */
        if (source == ZR_NULL && cs->preSemanticIrInitialized &&
            compiler_semantic_ir_slot_is_forgotten(cs, sourceSlot)) {
            destination = compiler_semantic_ir_find_slot(cs, destinationSlot);
            destinationPlace = destination != ZR_NULL &&
                            destination->valueId != ZR_VALUE_ID_INVALID
                    ? ZrParser_PlaceGraph_Get(
                              &cs->preSemanticIr.places, destination->placeId)
                    : ZR_NULL;
            if (destinationPlace != ZR_NULL &&
                destinationPlace->base.kind == ZR_PARSER_PLACE_BASE_TEMPORARY) {
                compiler_semantic_ir_push_forgotten_slot(cs, destinationSlot);
            }
        }
        return ZR_TRUE;
    }
    valueId = source->valueId;
    destination = compiler_semantic_ir_find_slot(cs, destinationSlot);
    if (destination != ZR_NULL) {
        destinationPlace = ZrParser_PlaceGraph_Get(
                &cs->preSemanticIr.places, destination->placeId);
        if (destination->valueId == valueId ||
            destinationPlace == ZR_NULL ||
            destinationPlace->base.kind != ZR_PARSER_PLACE_BASE_TEMPORARY) {
            return ZR_TRUE;
        }
    }
    binding = compiler_semantic_scalar_result_transfer(
            cs, sourceSlot, destinationSlot, sourceRange);
    if (binding != ZR_COMPILER_SEMANTIC_SCALAR_RESULT_NOT_APPLICABLE)
        return (TZrBool)(binding == ZR_COMPILER_SEMANTIC_SCALAR_RESULT_BOUND);
    /* A recycled temporary slot must name this expression, not its prior user. */
    return (TZrBool)(compiler_semantic_ir_add_temporary_slot(
            cs, destinationSlot, sourceRange, valueId) != ZR_NULL);
}

TZrBool compiler_semantic_ir_lower_store(SZrCompilerState *cs,
                                         TZrUInt32 stackSlot,
                                         TZrUInt32 valueSlot,
                                         SZrFileRange sourceRange) {
    const SZrSemanticIrInstruction *instruction;
    EZrInstructionCode opcode;

    if (compiler_stack_slot_is_reference_parameter(cs, stackSlot)) {
        return compiler_property_reference_store(cs, stackSlot, valueSlot, sourceRange);
    }
    if ((cs != ZR_NULL && cs->preSemanticIrCfgTerminated) ||
        (compiler_semantic_ir_find_slot(cs, stackSlot) == ZR_NULL &&
         compiler_semantic_ir_has_untyped_local_legacy_fallback(cs, stackSlot))) {
        /* Match lower_load: an untyped local has no canonical place to store. */
        emit_instruction(
                cs,
                create_instruction_1(
                        ZR_INSTRUCTION_ENUM(SET_STACK),
                        (TZrUInt16)stackSlot,
                        (TZrInt32)valueSlot));
        return ZR_TRUE;
    }
    if (cs != ZR_NULL && cs->preSemanticIrInitialized &&
        valueSlot != ZR_PARSER_SLOT_NONE &&
        compiler_semantic_ir_find_slot(cs, stackSlot) == ZR_NULL &&
        compiler_semantic_ir_has_untyped_local_legacy_fallback(cs, stackSlot)) {
        emit_instruction(
                cs,
                create_instruction_1(
                        ZR_INSTRUCTION_ENUM(SET_STACK),
                        (TZrUInt16)stackSlot,
                        (TZrInt32)valueSlot));
        return ZR_TRUE;
    }
    if (!compiler_semantic_ir_emit_store(
                cs, stackSlot, valueSlot, sourceRange)) {
        return ZR_FALSE;
    }
    if (!compiler_semantic_ir_propagate_contiguous_view(
                cs,
                stackSlot,
                valueSlot,
                sourceRange)) {
        return ZR_FALSE;
    }
    instruction = compiler_semantic_ir_last_instruction(cs);
    opcode = compiler_semantic_ir_exec_opcode(instruction);
    if (opcode != ZR_INSTRUCTION_ENUM(SET_STACK)) {
        return ZR_FALSE;
    }
    emit_instruction(
            cs,
            create_instruction_1(
                    opcode,
                    (TZrUInt16)stackSlot,
                    (TZrInt32)valueSlot));
    return ZR_TRUE;
}

static TZrBool compiler_semantic_ir_derive_ownership_result_type(
        SZrCompilerState *cs,
        EZrOwnershipBuiltinKind builtinKind,
        const SZrInferredType *sourceType,
        SZrInferredType *resultType) {
    if (cs == ZR_NULL || sourceType == ZR_NULL || resultType == ZR_NULL ||
        builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_NONE ||
        builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_RETURN_LOAN) {
        return ZR_FALSE;
    }
    ZrParser_InferredType_Copy(cs->state, resultType, sourceType);
    switch (builtinKind) {
        case ZR_OWNERSHIP_BUILTIN_KIND_UNIQUE:
            resultType->ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_UNIQUE;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_SHARE:
            resultType->ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_SHARED;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_DEGRADE:
            resultType->ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_WEAK;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_WAKE:
            resultType->ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_SHARED;
            resultType->referenceAccess = ZR_REFERENCE_ACCESS_NONE;
            resultType->isNullable = ZR_TRUE;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_BORROW:
            resultType->ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_BORROWED;
            resultType->referenceAccess = ZR_REFERENCE_ACCESS_READONLY;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_LOAN:
            resultType->ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_LOANED;
            resultType->referenceAccess = ZR_REFERENCE_ACCESS_WRITABLE;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_INTO_GC:
            resultType->ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
            resultType->referenceAccess = ZR_REFERENCE_ACCESS_NONE;
            resultType->gcBridgeKind = ZR_GC_BRIDGE_BOX;
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_DROP:
            break;
        case ZR_OWNERSHIP_BUILTIN_KIND_NONE:
        case ZR_OWNERSHIP_BUILTIN_KIND_RETURN_LOAN:
        default:
            return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrBool compiler_semantic_ir_lower_ownership_typed(
        SZrCompilerState *cs,
        EZrOwnershipBuiltinKind builtinKind,
        TZrUInt32 sourceSlot,
        TZrUInt32 resultSlot,
        const SZrInferredType *sourceType,
        TZrBool sourceIsFresh,
        SZrFileRange sourceRange) {
    const SZrSemanticIrInstruction *instruction;
    SZrCompilerSemanticIrSlot *result;
    SZrInferredType resultType;
    const SZrSemanticIrValue *value;
    TZrTypeId sourceTypeId;
    TZrTypeId resultTypeId = ZR_SEMANTIC_ID_INVALID;
    TZrValueId resultValueId;
    EZrInstructionCode opcode;

    if (cs == ZR_NULL || cs->semanticContext == ZR_NULL ||
        sourceType == ZR_NULL || sourceSlot == ZR_PARSER_SLOT_NONE) {
        return ZR_FALSE;
    }
    sourceTypeId = ZrParser_Semantic_RegisterInferredType(
            cs->semanticContext,
            sourceType,
            ZR_SEMANTIC_TYPE_KIND_UNKNOWN,
            ZR_NULL,
            ZR_NULL);
    ZrParser_InferredType_Init(cs->state, &resultType, sourceType->baseType);
    if (sourceTypeId == ZR_SEMANTIC_ID_INVALID ||
        !compiler_semantic_ir_derive_ownership_result_type(
                cs, builtinKind, sourceType, &resultType)) {
        ZrParser_InferredType_Free(cs->state, &resultType);
        return ZR_FALSE;
    }
    if (builtinKind != ZR_OWNERSHIP_BUILTIN_KIND_DROP) {
        resultTypeId = ZrParser_Semantic_RegisterInferredType(
                cs->semanticContext,
                &resultType,
                ZR_SEMANTIC_TYPE_KIND_UNKNOWN,
                ZR_NULL,
                ZR_NULL);
    }
    ZrParser_InferredType_Free(cs->state, &resultType);
    if (builtinKind != ZR_OWNERSHIP_BUILTIN_KIND_DROP &&
        resultTypeId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_FALSE;
    }
    if (!compiler_semantic_ir_emit_ownership(
                cs,
                builtinKind,
                sourceSlot,
                sourceTypeId,
                resultTypeId,
                sourceIsFresh,
                sourceRange)) {
        return ZR_FALSE;
    }
    instruction = compiler_semantic_ir_last_instruction(cs);
    opcode = builtinKind == ZR_OWNERSHIP_BUILTIN_KIND_UNIQUE
                     ? ZR_INSTRUCTION_ENUM(OWN_UNIQUE)
                     : compiler_semantic_ir_exec_opcode(instruction);
    if (opcode == ZR_INSTRUCTION_ENUM(ENUM_MAX)) {
        return ZR_FALSE;
    }
    resultValueId = instruction->resultValueId;
    if (resultValueId != ZR_VALUE_ID_INVALID) {
        result = compiler_semantic_ir_find_slot(cs, resultSlot);
        if (result == ZR_NULL) {
            result = compiler_semantic_ir_add_temporary_slot(
                    cs,
                    resultSlot,
                    sourceRange,
                    resultValueId);
            if (result == ZR_NULL) {
                return ZR_FALSE;
            }
        } else {
            value = ZrParser_SemanticIr_Value(
                    &cs->preSemanticIr, resultValueId);
            if (value == ZR_NULL) {
                return ZR_FALSE;
            }
            result->typeId = value->typeId;
            result->valueId = resultValueId;
        }
    }
    emit_instruction(
            cs,
            create_instruction_2(
                    opcode,
                    (TZrUInt16)resultSlot,
                    (TZrUInt16)sourceSlot,
                    0));
    return ZR_TRUE;
}

TZrBool compiler_semantic_ir_lower_ownership(
        SZrCompilerState *cs,
        EZrOwnershipBuiltinKind builtinKind,
        TZrUInt32 sourceSlot,
        TZrUInt32 resultSlot,
        SZrAstNode *sourceExpression,
        SZrFileRange sourceRange) {
    SZrInferredType sourceType;
    TZrBool inferred;
    TZrBool lowered;

    if (cs == ZR_NULL || sourceExpression == ZR_NULL) {
        return ZR_FALSE;
    }
    ZrParser_InferredType_Init(cs->state, &sourceType, ZR_VALUE_TYPE_OBJECT);
    inferred = ZrParser_ExpressionType_Infer(cs, sourceExpression, &sourceType);
    lowered = inferred && compiler_semantic_ir_lower_ownership_typed(
            cs,
            builtinKind,
            sourceSlot,
            resultSlot,
            &sourceType,
            ZR_FALSE,
            sourceRange);
    ZrParser_InferredType_Free(cs->state, &sourceType);
    return lowered;
}

TZrBool compiler_semantic_ir_lower_constructed_ownership(
        SZrCompilerState *cs,
        EZrOwnershipBuiltinKind builtinKind,
        TZrUInt32 sourceSlot,
        TZrUInt32 resultSlot,
        SZrAstNode *constructExpression,
        SZrFileRange sourceRange) {
    SZrInferredType sourceType;
    TZrBool inferred;
    TZrBool lowered;

    if (cs == ZR_NULL || constructExpression == ZR_NULL) {
        return ZR_FALSE;
    }
    ZrParser_InferredType_Init(cs->state, &sourceType, ZR_VALUE_TYPE_OBJECT);
    inferred = ZrParser_ExpressionType_Infer(
            cs, constructExpression, &sourceType);
    if (inferred) {
        sourceType.ownershipQualifier = ZR_OWNERSHIP_QUALIFIER_NONE;
        sourceType.referenceAccess = ZR_REFERENCE_ACCESS_NONE;
        sourceType.gcBridgeKind = ZR_GC_BRIDGE_NONE;
        sourceType.isNullable = ZR_FALSE;
    }
    lowered = inferred && compiler_semantic_ir_lower_ownership_typed(
            cs,
            builtinKind,
            sourceSlot,
            resultSlot,
            &sourceType,
            ZR_TRUE,
            sourceRange);
    ZrParser_InferredType_Free(cs->state, &sourceType);
    return lowered;
}

TZrBool compiler_semantic_ir_lower_value_construct(
        SZrCompilerState *cs,
        TZrUInt32 destinationSlot,
        TZrTypeId typeId,
        TZrSymbolId constructorId,
        const TZrUInt32 *argumentSlots,
        TZrSize argumentCount,
        SZrFileRange sourceRange) {
    return compiler_semantic_ir_lower_value_construct_to_place(
            cs,
            destinationSlot,
            ZR_PLACE_ID_INVALID,
            typeId,
            constructorId,
            argumentSlots,
            argumentCount,
            sourceRange);
}

TZrBool compiler_semantic_ir_lower_value_construct_to_place(
        SZrCompilerState *cs,
        TZrUInt32 destinationSlot,
        TZrPlaceId destinationPlaceId,
        TZrTypeId typeId,
        TZrSymbolId constructorId,
        const TZrUInt32 *argumentSlots,
        TZrSize argumentCount,
        SZrFileRange sourceRange) {
    SZrCompilerSemanticIrSlot destinationSnapshot;
    SZrCompilerSemanticIrSlot *destination;
    const SZrParserPlace *destinationPlace;
    SZrSemanticIrInstructionSpec spec;
    TZrValueId *operands = ZR_NULL;
    TZrValueId resultValueId;
    TZrBool success = ZR_FALSE;

    if (cs == ZR_NULL || typeId == ZR_SEMANTIC_ID_INVALID ||
        constructorId == ZR_SEMANTIC_ID_INVALID ||
        (argumentCount > 0U && argumentSlots == ZR_NULL)) {
        return ZR_FALSE;
    }
    if (!compiler_semantic_ir_materialize_slot_snapshot(
                cs, destinationSlot, sourceRange, &destinationSnapshot)) {
        return ZR_FALSE;
    }
    if (destinationPlaceId == ZR_PLACE_ID_INVALID) {
        destinationPlaceId = destinationSnapshot.placeId;
    }
    destinationPlace = ZrParser_PlaceGraph_Get(
            &cs->preSemanticIr.places, destinationPlaceId);
    if (destinationPlace == ZR_NULL) {
        return ZR_FALSE;
    }
    if (argumentCount > 0U) {
        operands = (TZrValueId *)ZrCore_Memory_RawMallocWithType(
                cs->state->global,
                sizeof(TZrValueId) * argumentCount,
                ZR_MEMORY_NATIVE_TYPE_ARRAY);
        if (operands == ZR_NULL) {
            return ZR_FALSE;
        }
        for (TZrSize index = 0U; index < argumentCount; index++) {
            SZrCompilerSemanticIrSlot *argument =
                    compiler_semantic_ir_materialize_slot(
                            cs, argumentSlots[index], sourceRange);
            if (argument == ZR_NULL || argument->valueId == ZR_VALUE_ID_INVALID) {
                goto cleanup;
            }
            operands[index] = argument->valueId;
        }
    }
    resultValueId = ZrParser_SemanticIr_AddValue(
            &cs->preSemanticIr, typeId, sourceRange);
    if (resultValueId == ZR_VALUE_ID_INVALID) {
        goto cleanup;
    }

    memset(&spec, 0, sizeof(spec));
    spec.opcode = ZR_SEMANTIC_IR_VALUE_CONSTRUCT;
    spec.typeId = typeId;
    spec.placeId = destinationPlaceId;
    spec.resultValueId = resultValueId;
    spec.symbolId = destinationSnapshot.symbolId;
    spec.constructorId = constructorId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.operands = operands;
    spec.operandCount = argumentCount;
    spec.sourceRange = sourceRange;
    if (!compiler_semantic_ir_emit(cs, &spec)) {
        goto cleanup;
    }
    destination = compiler_semantic_ir_find_slot(cs, destinationSlot);
    if (destination == ZR_NULL) {
        goto cleanup;
    }
    destination->typeId = typeId;
    destination->valueId = resultValueId;
    success = ZR_TRUE;

cleanup:
    if (operands != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(
                cs->state->global,
                operands,
                sizeof(TZrValueId) * argumentCount,
                ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
    return success;
}
