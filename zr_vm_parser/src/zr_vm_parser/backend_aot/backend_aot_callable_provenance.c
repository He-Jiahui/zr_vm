#include "backend_aot/backend_aot_callable_provenance.h"

#include "backend_aot/backend_aot_internal.h"
#include "compiler/compiler_instruction_slots.h"
#include "zr_vm_core/function.h"

static const SZrFunction *backend_aot_find_owner_child_function_by_stack_slot(const SZrFunction *ownerFunction,
                                                                              TZrUInt32 stackSlot) {
    if (ownerFunction == ZR_NULL || ownerFunction->childFunctionList == ZR_NULL) {
        return ZR_NULL;
    }

    if (ownerFunction->topLevelCallableBindings != ZR_NULL) {
        for (TZrUInt32 bindingIndex = 0; bindingIndex < ownerFunction->topLevelCallableBindingLength; bindingIndex++) {
            const SZrFunctionTopLevelCallableBinding *binding =
                    &ownerFunction->topLevelCallableBindings[bindingIndex];
            if (binding->stackSlot == stackSlot &&
                binding->callableChildIndex != ZR_FUNCTION_CALLABLE_CHILD_INDEX_NONE &&
                binding->callableChildIndex < ownerFunction->childFunctionLength) {
                return &ownerFunction->childFunctionList[binding->callableChildIndex];
            }
        }
    }

    if (ownerFunction->exportedVariables != ZR_NULL) {
        for (TZrUInt32 bindingIndex = 0; bindingIndex < ownerFunction->exportedVariableLength; bindingIndex++) {
            const SZrFunctionExportedVariable *binding = &ownerFunction->exportedVariables[bindingIndex];
            if (binding->stackSlot == stackSlot &&
                binding->callableChildIndex != ZR_FUNCTION_CALLABLE_CHILD_INDEX_NONE &&
                binding->callableChildIndex < ownerFunction->childFunctionLength) {
                return &ownerFunction->childFunctionList[binding->callableChildIndex];
            }
        }
    }

    return ZR_NULL;
}

/* The search below answers one question: which function does this slot hold here?
 * It walks back over every path that can lead to the instruction, and gives an
 * index only when each path ends at a write of the same function. A generated
 * direct call does not look at the slot again, so a guess would call the wrong
 * function. */
#define ZR_AOT_CALLABLE_SEARCH_MAX_SLOTS 16u
#define ZR_AOT_CALLABLE_SEARCH_MAX_DEPTH 64u
#define ZR_AOT_CALLABLE_SEARCH_NO_EDGE ((TZrUInt32)-1)

typedef struct SZrAotCallableSearch {
    const SZrAotFunctionTable *table;
    SZrState *state;
    const SZrFunction *function;
    TZrUInt32 depth;
    TZrUInt32 length;
    /* Jumps grouped by target: firstJump[target], then nextJump[jump]. */
    TZrUInt32 *firstJump;
    TZrUInt32 *nextJump;
    /* Pairs of instruction and slot still to visit, and a mark per pair. */
    TZrUInt32 *pending;
    TZrUInt32 pendingCount;
    TZrUInt8 *seen;
    TZrUInt32 slots[ZR_AOT_CALLABLE_SEARCH_MAX_SLOTS];
    TZrUInt32 slotCount;
    TZrUInt32 result;
    TZrBool nullMatters;
    TZrBool failed;
} SZrAotCallableSearch;

static void *backend_aot_callable_allocate(SZrState *state, TZrSize size) {
    return ZrCore_Memory_RawMallocWithType(state->global, size, ZR_MEMORY_NATIVE_TYPE_FUNCTION);
}

static void backend_aot_callable_release(SZrState *state, void *memory, TZrSize size) {
    if (memory != ZR_NULL) {
        ZrCore_Memory_RawFreeWithType(state->global, memory, size, ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    }
}

/* The slot an instruction may change. END_FINALLY restores only a pending return
 * value, CLOSE_SCOPE only clears resources, and a store through a reference needs
 * PROPERTY_REF_CREATE_LOCAL on the slot first; those cases are handled apart. */
static TZrBool backend_aot_callable_instruction_writes(const TZrInstruction *instruction, TZrUInt32 slot) {
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(END_FINALLY):
        case ZR_INSTRUCTION_ENUM(CLOSE_SCOPE):
        case ZR_INSTRUCTION_ENUM(PROPERTY_REF_STORE):
            return ZR_FALSE;
        /* Their other operands are constants, counts and sources. The shared rule
         * reads those as slots too, which is safe there but too vague here. */
        case ZR_INSTRUCTION_ENUM(GET_STACK):
        case ZR_INSTRUCTION_ENUM(SET_STACK):
        case ZR_INSTRUCTION_ENUM(GET_CONSTANT):
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL):
        case ZR_INSTRUCTION_ENUM(GET_CLOSURE):
        case ZR_INSTRUCTION_ENUM(SET_CLOSURE):
        case ZR_INSTRUCTION_ENUM(GETUPVAL):
        case ZR_INSTRUCTION_ENUM(SETUPVAL):
        case ZR_INSTRUCTION_ENUM(GET_GLOBAL):
        case ZR_INSTRUCTION_ENUM(GET_SUB_FUNCTION):
        case ZR_INSTRUCTION_ENUM(CREATE_CLOSURE):
        case ZR_INSTRUCTION_ENUM(GET_BY_INDEX):
        case ZR_INSTRUCTION_ENUM(SET_BY_INDEX):
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_BIND_ITEMS):
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT):
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_ITEMS):
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_GET_INT_ITEMS_PLAIN_DEST):
        case ZR_INSTRUCTION_ENUM(SUPER_ARRAY_SET_INT):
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
            return (TZrBool)(instruction->instruction.operandExtra == slot);
        default:
            return compiler_quickening_instruction_writes_slot(instruction, slot);
    }
}

static TZrBool backend_aot_callable_is_null_write(const SZrFunction *function, const TZrInstruction *instruction) {
    TZrInt32 constantIndex = instruction->instruction.operand.operand2[0];
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL):
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2):
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(GET_CONSTANT):
            return (TZrBool)(function->constantValueList != ZR_NULL && constantIndex >= 0 &&
                             (TZrUInt32)constantIndex < function->constantValueLength &&
                             function->constantValueList[constantIndex].type == ZR_VALUE_TYPE_NULL);
        default:
            return ZR_FALSE;
    }
}

/* Whether a function nested in owner assigns the captured variable. Inside the
 * owner itself, index is a stack slot; deeper down it is a closure variable. */
static TZrBool backend_aot_callable_capture_is_assigned(const SZrFunction *owner, TZrUInt32 index, TZrBool inStack,
                                                        TZrUInt32 depth) {
    if (owner->childFunctionList == ZR_NULL) return ZR_FALSE;
    if (depth > ZR_AOT_CALLABLE_SEARCH_MAX_DEPTH) return ZR_TRUE;
    for (TZrUInt32 childIndex = 0u; childIndex < owner->childFunctionLength; ++childIndex) {
        const SZrFunction *child = &owner->childFunctionList[childIndex];
        if (child->closureValueList == ZR_NULL) continue;
        for (TZrUInt32 closureIndex = 0u; closureIndex < child->closureValueLength; ++closureIndex) {
            const SZrFunctionClosureVariable *closure = &child->closureValueList[closureIndex];
            if (closure->index != index || (closure->inStack != ZR_FALSE) != (inStack != ZR_FALSE)) continue;
            for (TZrUInt32 i = 0u; child->instructionsList != ZR_NULL && i < child->instructionsLength; ++i) {
                const TZrInstruction *instruction = &child->instructionsList[i];
                if ((instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SET_CLOSURE) &&
                     (TZrUInt32)instruction->instruction.operand.operand2[0] == closureIndex) ||
                    (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SETUPVAL) &&
                     (TZrUInt32)instruction->instruction.operand.operand1[0] == closureIndex)) {
                    return ZR_TRUE;
                }
            }
            if (backend_aot_callable_capture_is_assigned(child, closureIndex, ZR_FALSE, depth + 1u)) return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

/* Whether the slot can change without an instruction of this function naming it. */
static TZrBool backend_aot_callable_slot_is_shared(const SZrFunction *function, TZrUInt32 slot) {
    for (TZrUInt32 i = 0u; i < function->instructionsLength; ++i) {
        const TZrInstruction *instruction = &function->instructionsList[i];
        if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(PROPERTY_REF_CREATE_LOCAL) &&
            (TZrUInt32)instruction->instruction.operand.operand2[0] == slot) {
            return ZR_TRUE;
        }
    }
    return backend_aot_callable_capture_is_assigned(function, slot, ZR_TRUE, 0u);
}

/* Target of a jump, or NO_EDGE. Pending break and continue also pass through
 * finally blocks, whose last instruction then jumps to the same target. */
static TZrUInt32 backend_aot_callable_jump_target(const SZrFunction *function, TZrUInt32 index) {
    const TZrInstruction *instruction = &function->instructionsList[index];
    TZrInt64 target;
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(JUMP):
        case ZR_INSTRUCTION_ENUM(JUMP_IF):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_BOOL_FALSE):
            target = (TZrInt64)index + instruction->instruction.operand.operand2[0] + 1;
            break;
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST):
        case ZR_INSTRUCTION_ENUM(JUMP_IF_NULL):
        case ZR_INSTRUCTION_ENUM(SUPER_ITER_MOVE_NEXT_JUMP_IF_FALSE):
        case ZR_INSTRUCTION_ENUM(SUPER_DYN_ITER_MOVE_NEXT_JUMP_IF_FALSE):
            target = (TZrInt64)index + (TZrInt16)instruction->instruction.operand.operand1[1] + 1;
            break;
        case ZR_INSTRUCTION_ENUM(SET_PENDING_RETURN):
        case ZR_INSTRUCTION_ENUM(SET_PENDING_BREAK):
        case ZR_INSTRUCTION_ENUM(SET_PENDING_CONTINUE):
            target = instruction->instruction.operand.operand2[0];
            break;
        default:
            return ZR_AOT_CALLABLE_SEARCH_NO_EDGE;
    }
    return target >= 0 && target < (TZrInt64)function->instructionsLength ? (TZrUInt32)target
                                                                          : ZR_AOT_CALLABLE_SEARCH_NO_EDGE;
}

static TZrBool backend_aot_callable_falls_through(const TZrInstruction *instruction) {
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(JUMP):
        case ZR_INSTRUCTION_ENUM(SET_PENDING_RETURN):
        case ZR_INSTRUCTION_ENUM(SET_PENDING_BREAK):
        case ZR_INSTRUCTION_ENUM(SET_PENDING_CONTINUE):
        case ZR_INSTRUCTION_ENUM(FUNCTION_RETURN):
        case ZR_INSTRUCTION_ENUM(THROW):
            return ZR_FALSE;
        default:
            return ZR_TRUE;
    }
}

/* Asks to visit instruction index for slot: did it write the slot, and if not,
 * what ran before it? */
static void backend_aot_callable_visit(SZrAotCallableSearch *search, TZrUInt32 index, TZrUInt32 slot) {
    TZrUInt32 slotIndex = 0u;
    TZrSize mark;
    while (slotIndex < search->slotCount && search->slots[slotIndex] != slot) ++slotIndex;
    if (slotIndex == search->slotCount) {
        if (slotIndex == ZR_AOT_CALLABLE_SEARCH_MAX_SLOTS || backend_aot_callable_slot_is_shared(search->function, slot)) {
            search->failed = ZR_TRUE;
            return;
        }
        search->slots[search->slotCount++] = slot;
    }
    mark = (TZrSize)slotIndex * search->length + index;
    if (search->seen[mark]) return;
    search->seen[mark] = 1u;
    search->pending[search->pendingCount++] = (TZrUInt32)mark;
}

/* Visits everything that can run just before instruction index. */
static void backend_aot_callable_visit_before(SZrAotCallableSearch *search, TZrUInt32 index, TZrUInt32 slot) {
    const SZrFunction *function = search->function;

    /* The value the caller passed in, or whatever an unset slot holds. */
    if (index == 0u) search->failed = ZR_TRUE;
    if (index > 0u && backend_aot_callable_falls_through(&function->instructionsList[index - 1u])) {
        backend_aot_callable_visit(search, index - 1u, slot);
    }
    for (TZrUInt32 jump = index < search->length ? search->firstJump[index] : ZR_AOT_CALLABLE_SEARCH_NO_EDGE;
         jump != ZR_AOT_CALLABLE_SEARCH_NO_EDGE && !search->failed;
         jump = search->nextJump[jump]) {
        EZrInstructionCode opcode = (EZrInstructionCode)function->instructionsList[jump].instruction.operationCode;
        backend_aot_callable_visit(search, jump, slot);
        if (opcode == ZR_INSTRUCTION_ENUM(SET_PENDING_RETURN)) {
            /* The return value slot is restored here; no call follows. */
            search->failed = ZR_TRUE;
        } else if (opcode == ZR_INSTRUCTION_ENUM(SET_PENDING_BREAK) ||
                   opcode == ZR_INSTRUCTION_ENUM(SET_PENDING_CONTINUE)) {
            for (TZrUInt32 i = 0u; i < search->length && !search->failed; ++i) {
                if (function->instructionsList[i].instruction.operationCode == ZR_INSTRUCTION_ENUM(END_FINALLY)) {
                    backend_aot_callable_visit(search, i, slot);
                }
            }
        }
    }
    /* A handler can start after any instruction since the start of its try block. */
    for (TZrUInt32 h = 0u; function->exceptionHandlerList != ZR_NULL && h < function->exceptionHandlerCount; ++h) {
        const SZrFunctionExceptionHandlerInfo *handler = &function->exceptionHandlerList[h];
        TZrBool isEntry = (TZrBool)(handler->hasFinally && (handler->finallyTargetInstructionOffset == index ||
                                                            handler->afterFinallyInstructionOffset == index));
        for (TZrUInt32 c = 0u; !isEntry && c < handler->catchClauseCount; ++c) {
            TZrUInt32 clause = handler->catchClauseStartIndex + c;
            isEntry = (TZrBool)(function->catchClauseList != ZR_NULL && clause < function->catchClauseCount &&
                                function->catchClauseList[clause].targetInstructionOffset == index);
        }
        if (!isEntry) continue;
        for (TZrUInt32 i = (TZrUInt32)handler->protectedStartInstructionOffset; i < index && !search->failed; ++i) {
            backend_aot_callable_visit(search, i, slot);
        }
    }
}

static TZrUInt32 backend_aot_resolve_callable_closure_function_index(const SZrAotFunctionTable *table,
                                                                     SZrState *state,
                                                                     const SZrFunction *function,
                                                                     TZrUInt32 closureIndex,
                                                                     TZrUInt32 depth);

/* Function that a writing instruction leaves in the slot. */
static TZrUInt32 backend_aot_callable_written_function(const SZrAotCallableSearch *search,
                                                       const TZrInstruction *instruction) {
    const SZrFunction *function = search->function;
    TZrUInt32 functionIndex = ZR_AOT_INVALID_FUNCTION_INDEX;
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(GET_CONSTANT):
        case ZR_INSTRUCTION_ENUM(CREATE_CLOSURE): {
            TZrInt32 constantIndex = instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(GET_CONSTANT)
                                             ? instruction->instruction.operand.operand2[0]
                                             : (TZrInt32)instruction->instruction.operand.operand1[0];
            (void)backend_aot_resolve_callable_constant_function_index(search->table, search->state, function,
                                                                       constantIndex, &functionIndex);
            return functionIndex;
        }
        case ZR_INSTRUCTION_ENUM(GET_SUB_FUNCTION): {
            TZrUInt32 childIndex = instruction->instruction.operand.operand1[0];
            return function->childFunctionList != ZR_NULL && childIndex < function->childFunctionLength
                           ? backend_aot_find_function_table_index(search->table,
                                                                   &function->childFunctionList[childIndex])
                           : ZR_AOT_INVALID_FUNCTION_INDEX;
        }
        case ZR_INSTRUCTION_ENUM(GET_CLOSURE):
            return backend_aot_resolve_callable_closure_function_index(
                    search->table, search->state, function,
                    (TZrUInt32)instruction->instruction.operand.operand2[0], search->depth + 1u);
        case ZR_INSTRUCTION_ENUM(GETUPVAL):
            return backend_aot_resolve_callable_closure_function_index(
                    search->table, search->state, function,
                    (TZrUInt32)instruction->instruction.operand.operand1[0], search->depth + 1u);
        default:
            return ZR_AOT_INVALID_FUNCTION_INDEX;
    }
}

static TZrBool backend_aot_callable_search_begin(SZrAotCallableSearch *search,
                                                 const SZrAotFunctionTable *table,
                                                 SZrState *state,
                                                 const SZrFunction *function,
                                                 TZrUInt32 depth) {
    memset(search, 0, sizeof(*search));
    search->table = table;
    search->state = state;
    search->function = function;
    search->depth = depth;
    search->length = function->instructionsLength;
    search->result = ZR_AOT_INVALID_FUNCTION_INDEX;
    search->nullMatters = ZR_TRUE;
    if (search->length == 0u || function->instructionsList == ZR_NULL || depth > ZR_AOT_CALLABLE_SEARCH_MAX_DEPTH ||
        search->length > (TZrUInt32)-1 / ZR_AOT_CALLABLE_SEARCH_MAX_SLOTS) {
        return ZR_FALSE;
    }
    search->firstJump = (TZrUInt32 *)backend_aot_callable_allocate(state, sizeof(TZrUInt32) * search->length);
    search->nextJump = (TZrUInt32 *)backend_aot_callable_allocate(state, sizeof(TZrUInt32) * search->length);
    search->pending = (TZrUInt32 *)backend_aot_callable_allocate(
            state, sizeof(TZrUInt32) * search->length * ZR_AOT_CALLABLE_SEARCH_MAX_SLOTS);
    search->seen = (TZrUInt8 *)backend_aot_callable_allocate(
            state, (TZrSize)search->length * ZR_AOT_CALLABLE_SEARCH_MAX_SLOTS);
    if (search->firstJump == ZR_NULL || search->nextJump == ZR_NULL || search->pending == ZR_NULL ||
        search->seen == ZR_NULL) {
        return ZR_FALSE;
    }
    memset(search->seen, 0, (TZrSize)search->length * ZR_AOT_CALLABLE_SEARCH_MAX_SLOTS);
    for (TZrUInt32 i = 0u; i < search->length; ++i) {
        search->firstJump[i] = ZR_AOT_CALLABLE_SEARCH_NO_EDGE;
        search->nextJump[i] = ZR_AOT_CALLABLE_SEARCH_NO_EDGE;
    }
    for (TZrUInt32 i = 0u; i < search->length; ++i) {
        TZrUInt32 target = backend_aot_callable_jump_target(function, i);
        if (target == ZR_AOT_CALLABLE_SEARCH_NO_EDGE) continue;
        search->nextJump[i] = search->firstJump[target];
        search->firstJump[target] = i;
    }
    return ZR_TRUE;
}

static void backend_aot_callable_search_end(SZrAotCallableSearch *search) {
    TZrSize length = search->length;
    backend_aot_callable_release(search->state, search->firstJump, sizeof(TZrUInt32) * length);
    backend_aot_callable_release(search->state, search->nextJump, sizeof(TZrUInt32) * length);
    backend_aot_callable_release(search->state, search->pending,
                                 sizeof(TZrUInt32) * length * ZR_AOT_CALLABLE_SEARCH_MAX_SLOTS);
    backend_aot_callable_release(search->state, search->seen, length * ZR_AOT_CALLABLE_SEARCH_MAX_SLOTS);
}

/* Follows the requested visits until every path has ended at a write. */
static TZrUInt32 backend_aot_callable_search_run(SZrAotCallableSearch *search) {
    while (search->pendingCount > 0u && !search->failed) {
        TZrUInt32 mark = search->pending[--search->pendingCount];
        TZrUInt32 index = mark % search->length;
        TZrUInt32 slot = search->slots[mark / search->length];
        const TZrInstruction *instruction = &search->function->instructionsList[index];
        TZrUInt32 functionIndex;

        if (!backend_aot_callable_instruction_writes(instruction, slot)) {
            backend_aot_callable_visit_before(search, index, slot);
            continue;
        }
        if (instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(GET_STACK) ||
            instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(SET_STACK)) {
            backend_aot_callable_visit_before(search, index, (TZrUInt32)instruction->instruction.operand.operand2[0]);
            continue;
        }
        if (!search->nullMatters && backend_aot_callable_is_null_write(search->function, instruction)) continue;
        functionIndex = backend_aot_callable_written_function(search, instruction);
        if (functionIndex == ZR_AOT_INVALID_FUNCTION_INDEX ||
            (search->result != ZR_AOT_INVALID_FUNCTION_INDEX && search->result != functionIndex)) {
            search->failed = ZR_TRUE;
        }
        search->result = functionIndex;
    }
    return search->failed ? ZR_AOT_INVALID_FUNCTION_INDEX : search->result;
}

/* Instructions that cannot start other code of the program. Any other may. */
static TZrBool backend_aot_callable_runs_nothing(const TZrInstruction *instruction) {
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(GET_STACK):
        case ZR_INSTRUCTION_ENUM(SET_STACK):
        case ZR_INSTRUCTION_ENUM(GET_CONSTANT):
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL):
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2):
        case ZR_INSTRUCTION_ENUM(GET_CLOSURE):
        case ZR_INSTRUCTION_ENUM(GETUPVAL):
        case ZR_INSTRUCTION_ENUM(GET_SUB_FUNCTION):
        case ZR_INSTRUCTION_ENUM(CREATE_CLOSURE):
        case ZR_INSTRUCTION_ENUM(JUMP):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

/* First instruction that can run while a closure over the slot exists. */
static TZrUInt32 backend_aot_callable_first_shared_instruction(const SZrAotCallableSearch *search, TZrUInt32 slot) {
    const SZrFunction *owner = search->function;
    TZrUInt32 first = search->length;
    TZrBool changed = ZR_TRUE;

    for (TZrUInt32 i = 0u; i < search->length && first == search->length; ++i) {
        const TZrInstruction *instruction = &owner->instructionsList[i];
        TZrUInt32 created;
        if (instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(GET_SUB_FUNCTION) &&
            instruction->instruction.operationCode != ZR_INSTRUCTION_ENUM(CREATE_CLOSURE)) {
            continue;
        }
        created = backend_aot_callable_written_function(search, instruction);
        if (created == ZR_AOT_INVALID_FUNCTION_INDEX) first = i;
        for (TZrUInt32 childIndex = 0u; owner->childFunctionList != ZR_NULL && childIndex < owner->childFunctionLength &&
                                        first == search->length; ++childIndex) {
            const SZrFunction *child = &owner->childFunctionList[childIndex];
            if (child->closureValueList == ZR_NULL ||
                backend_aot_find_function_table_index(search->table, child) != created) {
                continue;
            }
            for (TZrUInt32 c = 0u; c < child->closureValueLength; ++c) {
                if (child->closureValueList[c].inStack && child->closureValueList[c].index == slot) first = i;
            }
        }
    }
    /* Some other instruction creates it. */
    if (first == search->length) return 0u;
    while (changed) {
        changed = ZR_FALSE;
        for (TZrUInt32 i = first; i < search->length; ++i) {
            TZrUInt32 target = backend_aot_callable_jump_target(owner, i);
            if (target < first) {
                first = target;
                changed = ZR_TRUE;
            }
        }
    }
    return first;
}

/* A captured variable can be read at any time after the closure exists, so all
 * writes of its slot must agree. Its slot starts as null. That is harmless only
 * if the variable is set before anything can call the closure. */
static TZrUInt32 backend_aot_resolve_captured_slot_function_index(const SZrAotFunctionTable *table,
                                                                  SZrState *state,
                                                                  const SZrFunction *owner,
                                                                  TZrUInt32 slot,
                                                                  TZrUInt32 depth) {
    SZrAotCallableSearch search;
    TZrUInt32 result = ZR_AOT_INVALID_FUNCTION_INDEX;
    TZrBool written = ZR_FALSE;

    if (slot < owner->parameterCount) return ZR_AOT_INVALID_FUNCTION_INDEX;
    if (backend_aot_callable_search_begin(&search, table, state, owner, depth)) {
        search.nullMatters = ZR_FALSE;
        for (TZrUInt32 i = 0u; i < search.length && !search.failed; ++i) {
            if (!backend_aot_callable_instruction_writes(&owner->instructionsList[i], slot)) continue;
            written = ZR_TRUE;
            backend_aot_callable_visit(&search, i, slot);
        }
        result = backend_aot_callable_search_run(&search);
    }
    backend_aot_callable_search_end(&search);
    if (!written) {
        /* Slots that the loader fills have no instruction, only a binding. */
        return backend_aot_find_function_table_index(
                table, backend_aot_find_owner_child_function_by_stack_slot(owner, slot));
    }
    if (result == ZR_AOT_INVALID_FUNCTION_INDEX) return result;

    if (backend_aot_callable_search_begin(&search, table, state, owner, depth)) {
        for (TZrUInt32 i = backend_aot_callable_first_shared_instruction(&search, slot);
             i < search.length && !search.failed; ++i) {
            if (!backend_aot_callable_runs_nothing(&owner->instructionsList[i])) {
                backend_aot_callable_visit_before(&search, i, slot);
            }
        }
        (void)backend_aot_callable_search_run(&search);
    } else {
        search.failed = ZR_TRUE;
    }
    backend_aot_callable_search_end(&search);
    return search.failed ? ZR_AOT_INVALID_FUNCTION_INDEX : result;
}

static TZrUInt32 backend_aot_resolve_callable_closure_function_index(const SZrAotFunctionTable *table,
                                                                     SZrState *state,
                                                                     const SZrFunction *function,
                                                                     TZrUInt32 closureIndex,
                                                                     TZrUInt32 depth) {
    const SZrFunctionClosureVariable *closure;
    const SZrFunction *owner = function->ownerFunction;

    if (owner == ZR_NULL || function->closureValueList == ZR_NULL || closureIndex >= function->closureValueLength ||
        depth > ZR_AOT_CALLABLE_SEARCH_MAX_DEPTH) {
        return ZR_AOT_INVALID_FUNCTION_INDEX;
    }
    closure = &function->closureValueList[closureIndex];
    return closure->inStack ? backend_aot_resolve_captured_slot_function_index(table, state, owner, closure->index, depth)
                            : backend_aot_resolve_callable_closure_function_index(table, state, owner, closure->index,
                                                                                  depth + 1u);
}

TZrUInt32 backend_aot_resolve_callable_slot_function_index_before_instruction(const SZrAotFunctionTable *table,
                                                                              SZrState *state,
                                                                              const SZrFunction *function,
                                                                              TZrUInt32 instructionLimit,
                                                                              TZrUInt32 slotIndex) {
    SZrAotCallableSearch search;
    TZrUInt32 result = ZR_AOT_INVALID_FUNCTION_INDEX;

    if (table == ZR_NULL || state == ZR_NULL || state->global == ZR_NULL || function == ZR_NULL ||
        instructionLimit > function->instructionsLength) {
        return ZR_AOT_INVALID_FUNCTION_INDEX;
    }
    if (backend_aot_callable_search_begin(&search, table, state, function, 0u)) {
        backend_aot_callable_visit_before(&search, instructionLimit, slotIndex);
        result = backend_aot_callable_search_run(&search);
    }
    backend_aot_callable_search_end(&search);
    return result;
}
