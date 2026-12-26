/* Emits a second version of each function that only computes with numbers and booleans.
 *
 * It keeps its values in local variables instead of VM slots and calls other such functions directly. It changes
 * nothing outside itself. So when it cannot finish (overflow, division by zero, deep recursion, a debugger), it
 * gives up, and the caller runs the ordinary version from the start, which raises errors as usual. */
#include "backend_aot/backend_aot_llvm_scalar_function.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "backend_aot/backend_aot_callable_provenance.h"
#include "backend_aot/backend_aot_llvm_fast_path.h"
#include "backend_aot/backend_aot_llvm_safepoint.h"
#include "backend_aot/backend_aot_llvm_text_emit.h"
#include "zr_vm_core/debug.h"

#define SCALAR_MAX_INSTRUCTIONS 2000u
#define SCALAR_MAX_SLOTS 256u
#define SCALAR_NO_SLOT UINT32_MAX

typedef enum EZrScalarKind {
    SCALAR_UNSUPPORTED = 0,
    SCALAR_COPY,
    SCALAR_CONSTANT,
    SCALAR_FORGET, /* the slot gets a value that the scalar version does not hold */
    SCALAR_ADD,
    SCALAR_SUB,
    SCALAR_MUL,
    SCALAR_DIVIDE,
    SCALAR_BITS,
    SCALAR_COMPARE,
    SCALAR_FLOAT_OPERATION,
    SCALAR_NOT,
    SCALAR_NEGATE,
    SCALAR_TO_FLOAT,
    SCALAR_JUMP,
    SCALAR_JUMP_IF_FALSE,
    SCALAR_JUMP_COMPARE,
    SCALAR_CALL,
    SCALAR_RETURN
} EZrScalarKind;

/* One bytecode instruction. A fused instruction first copies a slot, then stores a constant, then computes. */
typedef struct SZrScalarStep {
    EZrScalarKind kind;
    const TZrChar *operation;
    TZrUInt8 operandType;
    TZrBool rightIsConstant;
    TZrUInt32 destination;
    TZrUInt32 left;
    TZrUInt32 right; /* a slot, or a constant index */
    TZrInt64 target;
    TZrUInt32 copyFrom;
    TZrUInt32 copyTo;
    TZrUInt32 constantTo;
    TZrUInt32 forget[2];
    TZrUInt32 modulus; /* constant index of a final remainder */
} SZrScalarStep;

EZrValueType backend_aot_llvm_scalar_value_type(TZrUInt8 type) {
    switch (type) {
        case ZR_AOT_LLVM_SCALAR_INT: return ZR_VALUE_TYPE_INT64;
        case ZR_AOT_LLVM_SCALAR_BOOL: return ZR_VALUE_TYPE_BOOL;
        case ZR_AOT_LLVM_SCALAR_FLOAT: return ZR_VALUE_TYPE_DOUBLE;
        default: return ZR_VALUE_TYPE_NULL;
    }
}

static TZrUInt8 scalar_type_of(EZrValueType type) {
    switch (type) {
        case ZR_VALUE_TYPE_INT64: return ZR_AOT_LLVM_SCALAR_INT;
        case ZR_VALUE_TYPE_BOOL: return ZR_AOT_LLVM_SCALAR_BOOL;
        case ZR_VALUE_TYPE_DOUBLE: return ZR_AOT_LLVM_SCALAR_FLOAT;
        default: return ZR_AOT_LLVM_SCALAR_OTHER;
    }
}

TZrBool backend_aot_llvm_scalar_call_site(const TZrInstruction *instruction, SZrAotLlvmScalarCallSite *outSite) {
    outSite->destination = instruction->instruction.operandExtra;
    outSite->callee = instruction->instruction.operand.operand1[0];
    outSite->argumentCount = 0u;
    outSite->isTail = ZR_FALSE;
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(FUNCTION_TAIL_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_TAIL_CALL):
            outSite->isTail = ZR_TRUE;
            outSite->argumentCount = instruction->instruction.operand.operand1[1];
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(FUNCTION_CALL):
        case ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL):
            outSite->argumentCount = instruction->instruction.operand.operand1[1];
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_TAIL_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_TAIL_CALL_NO_ARGS):
            outSite->isTail = ZR_TRUE;
            return ZR_TRUE;
        case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_CALL_NO_ARGS):
        case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):
            return ZR_TRUE;
        default:
            return ZR_FALSE;
    }
}

/* Decode the forms that also leave an operand in a slot. */
static TZrBool decode_fused(const TZrInstruction *instruction, SZrScalarStep *step) {
    const TZrUInt8 *slots = instruction->instruction.operand.operand0;

#define FUSED(KIND, OPERATION, FORM)                                                                                   \
    step->kind = KIND;                                                                                                 \
    step->operation = OPERATION;                                                                                       \
    goto FORM
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_CONST): FUSED(SCALAR_ADD, "add", load_constant);
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_CONST): FUSED(SCALAR_SUB, "sub", load_constant);
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_CONST): FUSED(SCALAR_MUL, "mul", load_constant);
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_CONST): FUSED(SCALAR_DIVIDE, "sdiv", load_constant);
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_CONST): FUSED(SCALAR_DIVIDE, "srem", load_constant);
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_CONST): FUSED(SCALAR_ADD, "add", load_stack_constant);
        case ZR_INSTRUCTION_ENUM(SUB_SIGNED_LOAD_STACK_CONST): FUSED(SCALAR_SUB, "sub", load_stack_constant);
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK_CONST): FUSED(SCALAR_MUL, "mul", load_stack_constant);
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED_LOAD_STACK_CONST): FUSED(SCALAR_DIVIDE, "sdiv", load_stack_constant);
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED_LOAD_STACK_CONST): FUSED(SCALAR_DIVIDE, "srem", load_stack_constant);
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK): FUSED(SCALAR_ADD, "add", load_stack);
        case ZR_INSTRUCTION_ENUM(MUL_SIGNED_LOAD_STACK): FUSED(SCALAR_MUL, "mul", load_stack);
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_LOAD_STACK_LOAD_CONST):
            step->constantTo = slots[2];
            FUSED(SCALAR_ADD, "add", load_stack_constant);
        case ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST):
            step->modulus = instruction->instruction.operand.operand1[1];
            FUSED(SCALAR_ADD, "add", load_stack);
        default:
            return ZR_FALSE;
    }
#undef FUSED

load_constant:
    step->constantTo = slots[1];
    step->left = slots[0];
    step->right = instruction->instruction.operand.operand1[1];
    step->rightIsConstant = ZR_TRUE;
    return ZR_TRUE;
load_stack_constant:
    step->copyFrom = slots[0];
    step->copyTo = slots[1];
    step->left = slots[1];
    step->right = instruction->instruction.operand.operand1[1];
    step->rightIsConstant = ZR_TRUE;
    return ZR_TRUE;
load_stack:
    step->left = slots[0];
    step->right = slots[1];
    return ZR_TRUE;
}

static void decode(const TZrInstruction *instruction, TZrUInt32 index, SZrScalarStep *step) {
    SZrAotLlvmFastPathPlan plan;
    SZrAotLlvmScalarCallSite site;

    memset(step, 0, sizeof(*step));
    step->operandType = ZR_AOT_LLVM_SCALAR_INT;
    step->destination = instruction->instruction.operandExtra;
    step->left = instruction->instruction.operand.operand1[0];
    step->right = instruction->instruction.operand.operand1[1];
    step->copyFrom = step->copyTo = step->constantTo = step->modulus = SCALAR_NO_SLOT;
    step->forget[0] = step->forget[1] = SCALAR_NO_SLOT;
    if (decode_fused(instruction, step)) return;
    if (backend_aot_llvm_scalar_call_site(instruction, &site)) {
        step->kind = SCALAR_CALL;
        return;
    }
    switch (instruction->instruction.operationCode) {
        case ZR_INSTRUCTION_ENUM(GETUPVAL):
        case ZR_INSTRUCTION_ENUM(GET_CLOSURE):
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL):
            step->kind = SCALAR_FORGET;
            step->forget[0] = step->destination;
            return;
        case ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2):
            step->kind = SCALAR_FORGET;
            step->forget[0] = step->destination;
            step->forget[1] = step->left;
            return;
        case ZR_INSTRUCTION_ENUM(DIV_SIGNED):
            step->kind = SCALAR_DIVIDE;
            step->operation = "sdiv";
            return;
        case ZR_INSTRUCTION_ENUM(MOD_SIGNED):
            step->kind = SCALAR_DIVIDE;
            step->operation = "srem";
            return;
        case ZR_INSTRUCTION_ENUM(NEG_SIGNED): step->kind = SCALAR_NEGATE; return;
        case ZR_INSTRUCTION_ENUM(TO_FLOAT_SIGNED): step->kind = SCALAR_TO_FLOAT; return;
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_BOOL):
            step->kind = SCALAR_NOT;
            step->operandType = ZR_AOT_LLVM_SCALAR_BOOL;
            return;
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_SIGNED_CONST):
            step->kind = SCALAR_COMPARE;
            step->operation = "eq";
            step->rightIsConstant = ZR_TRUE;
            return;
        case ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL):
        case ZR_INSTRUCTION_ENUM(LOGICAL_NOT_EQUAL_BOOL):
            step->kind = SCALAR_COMPARE;
            step->operation = instruction->instruction.operationCode == ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_BOOL) ? "eq"
                                                                                                               : "ne";
            step->operandType = ZR_AOT_LLVM_SCALAR_BOOL;
            return;
        case ZR_INSTRUCTION_ENUM(FUNCTION_RETURN):
            step->kind = step->destination == 1u ? SCALAR_RETURN : SCALAR_UNSUPPORTED;
            return;
        default:
            break;
    }

    plan = backend_aot_llvm_fast_path_plan(instruction->instruction.operationCode);
    step->operation = plan.operation;
    step->rightIsConstant = plan.rightIsConstant;
    switch (plan.kind) {
        case FAST_COPY:
            step->kind = SCALAR_COPY;
            step->left = (TZrUInt32)instruction->instruction.operand.operand2[0];
            return;
        case FAST_CONSTANT:
            step->kind = SCALAR_CONSTANT;
            step->right = (TZrUInt32)instruction->instruction.operand.operand2[0];
            return;
        case FAST_ADD: step->kind = SCALAR_ADD; return;
        case FAST_SUB: step->kind = SCALAR_SUB; return;
        case FAST_MUL: step->kind = SCALAR_MUL; return;
        case FAST_DIV:
        case FAST_MOD: step->kind = SCALAR_DIVIDE; return;
        case FAST_BITS: step->kind = SCALAR_BITS; return;
        case FAST_COMPARE_FLOAT: step->operandType = ZR_AOT_LLVM_SCALAR_FLOAT; /* fall through */
        case FAST_COMPARE_INT: step->kind = SCALAR_COMPARE; return;
        case FAST_FLOAT:
            step->kind = SCALAR_FLOAT_OPERATION;
            step->operandType = ZR_AOT_LLVM_SCALAR_FLOAT;
            return;
        case FAST_JUMP:
            step->kind = SCALAR_JUMP;
            step->target = (TZrInt64)index + instruction->instruction.operand.operand2[0] + 1;
            return;
        case FAST_JUMP_IF_FALSE:
            step->kind = SCALAR_JUMP_IF_FALSE;
            step->operandType = ZR_AOT_LLVM_SCALAR_BOOL;
            step->left = step->destination;
            step->target = (TZrInt64)index + instruction->instruction.operand.operand2[0] + 1;
            return;
        case FAST_JUMP_COMPARE:
            step->kind = SCALAR_JUMP_COMPARE;
            step->target = (TZrInt64)index + (TZrInt16)step->right + 1;
            step->right = step->left;
            step->left = step->destination;
            return;
        default:
            return;
    }
}

/* ---- Which functions qualify ---- */

typedef struct SZrScalarFlow {
    const SZrAotLlvmScalarFunctions *functions;
    const SZrAotLlvmScalarFunction *self;
    TZrUInt32 slotCount;
    TZrUInt8 *types; /* slotCount types on entry to each instruction */
    TZrBool *reached;
    TZrBool changed;
    TZrBool valid;
    TZrUInt8 result;
} SZrScalarFlow;

static TZrUInt8 join(TZrUInt8 left, TZrUInt8 right) {
    if (left == ZR_AOT_LLVM_SCALAR_NONE || left == right) return right;
    return right == ZR_AOT_LLVM_SCALAR_NONE ? left : (TZrUInt8)ZR_AOT_LLVM_SCALAR_OTHER;
}

static void flow_to(SZrScalarFlow *flow, TZrInt64 target, const TZrUInt8 *types) {
    TZrUInt8 *entry;

    if (target < 0 || target >= (TZrInt64)flow->self->function->instructionsLength) {
        flow->valid = ZR_FALSE;
        return;
    }
    entry = flow->types + (TZrSize)target * flow->slotCount;
    if (!flow->reached[target]) {
        flow->reached[target] = ZR_TRUE;
        flow->changed = ZR_TRUE;
        memcpy(entry, types, flow->slotCount);
        return;
    }
    for (TZrUInt32 slot = 0u; slot < flow->slotCount; slot++) {
        TZrUInt8 joined = join(entry[slot], types[slot]);
        if (joined != entry[slot]) {
            entry[slot] = joined;
            flow->changed = ZR_TRUE;
        }
    }
}

static const SZrTypeValue *scalar_constant(const SZrFunction *function, TZrUInt32 index) {
    return function->constantValueList != ZR_NULL && index < function->constantValueLength
                   ? &function->constantValueList[index]
                   : ZR_NULL;
}

static TZrUInt8 constant_type(const SZrFunction *function, TZrUInt32 index) {
    const SZrTypeValue *constant = scalar_constant(function, index);
    return constant != ZR_NULL ? scalar_type_of(constant->type) : (TZrUInt8)ZR_AOT_LLVM_SCALAR_OTHER;
}

static TZrUInt8 read_type(SZrScalarFlow *flow, const TZrUInt8 *types, TZrUInt32 slot) {
    if (slot < flow->slotCount) return types[slot];
    flow->valid = ZR_FALSE;
    return ZR_AOT_LLVM_SCALAR_OTHER;
}

static void write_type(SZrScalarFlow *flow, TZrUInt8 *types, TZrUInt32 slot, TZrUInt8 type) {
    if (slot < flow->slotCount) types[slot] = type;
    else flow->valid = ZR_FALSE;
}

static void need_type(SZrScalarFlow *flow, const TZrUInt8 *types, TZrUInt32 slot, TZrUInt8 type) {
    if (read_type(flow, types, slot) != type) flow->valid = ZR_FALSE;
}

/* The scalar version divides by a constant only when that can neither fail nor overflow. */
static TZrBool divisor_is_positive(const SZrFunction *function, TZrUInt32 index) {
    const SZrTypeValue *constant = scalar_constant(function, index);
    return (TZrBool)(constant != ZR_NULL && constant->type == ZR_VALUE_TYPE_INT64 &&
                     constant->value.nativeObject.nativeInt64 > 0);
}

static void flow_call(SZrScalarFlow *flow, TZrUInt8 *types, TZrUInt32 index, TZrBool *outContinues) {
    const SZrFunction *function = flow->self->function;
    TZrUInt32 calleeIndex = flow->self->callees[index];
    const SZrAotLlvmScalarFunction *callee;
    SZrAotLlvmScalarCallSite site;

    *outContinues = ZR_FALSE;
    (void)backend_aot_llvm_scalar_call_site(&function->instructionsList[index], &site);
    if (calleeIndex >= flow->functions->count || !flow->functions->functions[calleeIndex].eligible) {
        flow->valid = ZR_FALSE;
        return;
    }
    callee = &flow->functions->functions[calleeIndex];
    if (callee->function->parameterCount != site.argumentCount) {
        flow->valid = ZR_FALSE;
        return;
    }
    for (TZrUInt32 argument = 0u; argument < site.argumentCount; argument++) {
        need_type(flow, types, site.callee + 1u + argument, callee->parameters[argument]);
    }
    /* A callee whose result is not known yet may be this function: come back when it is. */
    if (!flow->valid || callee->result == ZR_AOT_LLVM_SCALAR_NONE) return;
    if (site.isTail) {
        flow->result = join(flow->result, callee->result);
        return;
    }
    for (TZrUInt32 slot = 0u; slot <= site.argumentCount; slot++) {
        write_type(flow, types, site.callee + slot, ZR_AOT_LLVM_SCALAR_OTHER);
    }
    write_type(flow, types, site.destination, callee->result);
    *outContinues = ZR_TRUE;
}

static void flow_step(SZrScalarFlow *flow, TZrUInt32 index, TZrUInt8 *types) {
    const SZrFunction *function = flow->self->function;
    TZrBool continues = ZR_TRUE;
    SZrScalarStep step;

    decode(&function->instructionsList[index], index, &step);
    if (step.copyFrom != SCALAR_NO_SLOT) {
        write_type(flow, types, step.copyTo, read_type(flow, types, step.copyFrom));
    }
    if (step.constantTo != SCALAR_NO_SLOT) {
        write_type(flow, types, step.constantTo, constant_type(function, step.right));
    }
    switch (step.kind) {
        case SCALAR_COPY:
            write_type(flow, types, step.destination, read_type(flow, types, step.left));
            break;
        case SCALAR_CONSTANT:
            write_type(flow, types, step.destination, constant_type(function, step.right));
            break;
        case SCALAR_FORGET:
            for (TZrUInt32 item = 0u; item < 2u; item++) {
                if (step.forget[item] != SCALAR_NO_SLOT) {
                    write_type(flow, types, step.forget[item], ZR_AOT_LLVM_SCALAR_OTHER);
                }
            }
            break;
        case SCALAR_DIVIDE:
            if (step.rightIsConstant && !divisor_is_positive(function, step.right)) flow->valid = ZR_FALSE;
            /* fall through */
        case SCALAR_ADD:
        case SCALAR_SUB:
        case SCALAR_MUL:
        case SCALAR_BITS:
        case SCALAR_FLOAT_OPERATION:
        case SCALAR_COMPARE:
            need_type(flow, types, step.left, step.operandType);
            if (!step.rightIsConstant) need_type(flow, types, step.right, step.operandType);
            else if (constant_type(function, step.right) != step.operandType) flow->valid = ZR_FALSE;
            if (step.modulus != SCALAR_NO_SLOT && !divisor_is_positive(function, step.modulus)) flow->valid = ZR_FALSE;
            write_type(flow, types, step.destination,
                       step.kind == SCALAR_COMPARE ? (TZrUInt8)ZR_AOT_LLVM_SCALAR_BOOL : step.operandType);
            break;
        case SCALAR_NOT:
        case SCALAR_NEGATE:
        case SCALAR_TO_FLOAT:
            need_type(flow, types, step.left, step.operandType);
            write_type(flow, types, step.destination,
                       step.kind == SCALAR_TO_FLOAT ? (TZrUInt8)ZR_AOT_LLVM_SCALAR_FLOAT : step.operandType);
            break;
        case SCALAR_JUMP:
            flow_to(flow, step.target, types);
            return;
        case SCALAR_JUMP_COMPARE:
            if (!step.rightIsConstant) need_type(flow, types, step.right, step.operandType);
            else if (constant_type(function, step.right) != step.operandType) flow->valid = ZR_FALSE;
            /* fall through */
        case SCALAR_JUMP_IF_FALSE:
            need_type(flow, types, step.left, step.operandType);
            flow_to(flow, step.target, types);
            break;
        case SCALAR_CALL:
            flow_call(flow, types, index, &continues);
            break;
        case SCALAR_RETURN:
            flow->result = join(flow->result, read_type(flow, types, step.left));
            return;
        default:
            flow->valid = ZR_FALSE;
            return;
    }
    if (continues && flow->valid) flow_to(flow, (TZrInt64)index + 1, types);
}

/* Types on entry to every instruction, given what is known about the callees. Free the flow in every case. */
static TZrBool flow_run(SZrScalarFlow *flow,
                        const SZrAotLlvmScalarFunctions *functions,
                        const SZrAotLlvmScalarFunction *self) {
    const SZrFunction *function = self->function;
    TZrUInt8 types[SCALAR_MAX_SLOTS];

    memset(flow, 0, sizeof(*flow));
    flow->functions = functions;
    flow->self = self;
    flow->slotCount = function->stackSize;
    flow->types = calloc(function->instructionsLength, flow->slotCount);
    flow->reached = calloc(function->instructionsLength, sizeof(*flow->reached));
    if (flow->types == ZR_NULL || flow->reached == ZR_NULL) return ZR_FALSE;
    flow->valid = ZR_TRUE;
    memset(types, ZR_AOT_LLVM_SCALAR_OTHER, flow->slotCount);
    for (TZrUInt32 slot = 0u; slot < function->parameterCount; slot++) types[slot] = self->parameters[slot];
    flow_to(flow, 0, types);
    do {
        flow->changed = ZR_FALSE;
        for (TZrUInt32 index = 0u; index < function->instructionsLength && flow->valid; index++) {
            if (!flow->reached[index]) continue;
            memcpy(types, flow->types + (TZrSize)index * flow->slotCount, flow->slotCount);
            flow_step(flow, index, types);
        }
    } while (flow->changed && flow->valid);
    return ZR_TRUE;
}

static void flow_free(SZrScalarFlow *flow) {
    free(flow->types);
    free(flow->reached);
}

/* What can be told without looking at types. */
static TZrBool may_be_scalar(SZrAotLlvmScalarFunction *candidate) {
    const SZrFunction *function = candidate->function;
    SZrScalarStep step;

    if (function->hasVariableArguments || function->exceptionHandlerCount != 0u ||
        function->parameterCount > ZR_AOT_LLVM_SCALAR_MAX_PARAMETERS || function->stackSize == 0u ||
        function->stackSize > SCALAR_MAX_SLOTS || function->parameterCount > function->stackSize ||
        function->instructionsLength == 0u || function->instructionsLength > SCALAR_MAX_INSTRUCTIONS) {
        return ZR_FALSE;
    }
    for (TZrUInt32 index = 0u; index < function->instructionsLength; index++) {
        decode(&function->instructionsList[index], index, &step);
        if (step.kind == SCALAR_UNSUPPORTED) return ZR_FALSE;
        if (step.kind == SCALAR_CALL) candidate->hasCalls = ZR_TRUE;
    }
    for (TZrUInt32 slot = 0u; slot < function->parameterCount; slot++) {
        candidate->parameters[slot] = ZR_AOT_LLVM_SCALAR_OTHER;
        for (TZrUInt32 index = 0u; index < function->typedLocalBindingLength; index++) {
            const SZrFunctionTypedLocalBinding *binding = &function->typedLocalBindings[index];
            if (binding->stackSlot != slot) continue;
            /* Callers check the values they pass, so a wrong declaration only makes this version unused. */
            if (!binding->type.isNullable && !binding->type.isArray) {
                candidate->parameters[slot] = scalar_type_of(binding->type.baseType);
            }
            break;
        }
        if (candidate->parameters[slot] == ZR_AOT_LLVM_SCALAR_OTHER) return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrBool find_callees(SZrAotLlvmScalarFunction *candidate, SZrState *state, const SZrAotFunctionTable *table) {
    const SZrFunction *function = candidate->function;
    SZrAotLlvmScalarCallSite site;

    candidate->callees = malloc(function->instructionsLength * sizeof(*candidate->callees));
    if (candidate->callees == ZR_NULL) return ZR_FALSE;
    for (TZrUInt32 index = 0u; index < function->instructionsLength; index++) {
        candidate->callees[index] = ZR_AOT_INVALID_FUNCTION_INDEX;
        if (backend_aot_llvm_scalar_call_site(&function->instructionsList[index], &site)) {
            candidate->callees[index] = backend_aot_resolve_callable_slot_function_index_before_instruction(
                    table, state, function, index, site.callee);
        }
    }
    return ZR_TRUE;
}

/* Start by assuming that every candidate qualifies and that no result is known. Each round can only refute a
 * candidate or raise a result, so this ends. */
static TZrBool settle(SZrAotLlvmScalarFunctions *functions) {
    TZrBool changed;

    do {
        changed = ZR_FALSE;
        for (TZrUInt32 index = 0u; index < functions->count; index++) {
            SZrAotLlvmScalarFunction *candidate = &functions->functions[index];
            SZrScalarFlow flow;
            TZrBool ran;

            if (!candidate->eligible) continue;
            ran = flow_run(&flow, functions, candidate);
            if (ran && (!flow.valid || flow.result == ZR_AOT_LLVM_SCALAR_OTHER)) {
                candidate->eligible = ZR_FALSE;
                changed = ZR_TRUE;
            } else if (ran && flow.result != candidate->result) {
                candidate->result = flow.result;
                changed = ZR_TRUE;
            }
            flow_free(&flow);
            if (!ran) return ZR_FALSE;
        }
        if (changed) continue;
        /* A function that never returns has no scalar version, and neither has one that calls it. */
        for (TZrUInt32 index = 0u; index < functions->count; index++) {
            SZrAotLlvmScalarFunction *candidate = &functions->functions[index];
            if (candidate->eligible && candidate->result == ZR_AOT_LLVM_SCALAR_NONE) {
                candidate->eligible = ZR_FALSE;
                changed = ZR_TRUE;
            }
        }
    } while (changed);
    return ZR_TRUE;
}

TZrBool backend_aot_llvm_scalar_functions_init(SZrAotLlvmScalarFunctions *functions,
                                               SZrState *state,
                                               const SZrAotFunctionTable *table) {
    memset(functions, 0, sizeof(*functions));
    if (table->indexSpace == 0u) return ZR_TRUE;
    functions->functions = calloc(table->indexSpace, sizeof(*functions->functions));
    if (functions->functions == ZR_NULL) return ZR_FALSE;
    functions->count = table->indexSpace;
    for (TZrUInt32 index = 0u; index < table->count; index++) {
        const SZrAotFunctionEntry *entry = &table->entries[index];
        SZrAotLlvmScalarFunction *candidate;

        if (entry->function == ZR_NULL || entry->flatIndex >= functions->count) continue;
        candidate = &functions->functions[entry->flatIndex];
        candidate->function = entry->function;
        candidate->eligible = may_be_scalar(candidate);
        if (candidate->eligible && !find_callees(candidate, state, table)) return ZR_FALSE;
    }
    if (!settle(functions)) return ZR_FALSE;
    for (TZrUInt32 index = 0u; index < functions->count; index++) {
        if (functions->functions[index].eligible) functions->any = ZR_TRUE;
    }
    return ZR_TRUE;
}

void backend_aot_llvm_scalar_functions_free(SZrAotLlvmScalarFunctions *functions) {
    for (TZrUInt32 index = 0u; index < functions->count; index++) free(functions->functions[index].callees);
    free(functions->functions);
    memset(functions, 0, sizeof(*functions));
}

const SZrAotLlvmScalarFunction *backend_aot_llvm_scalar_call_target(const SZrAotLlvmScalarFunctions *functions,
                                                                    SZrState *state,
                                                                    const SZrAotFunctionTable *table,
                                                                    const SZrFunction *caller,
                                                                    TZrUInt32 instructionIndex,
                                                                    TZrUInt32 *outFlatIndex) {
    SZrAotLlvmScalarCallSite site;
    TZrUInt32 flatIndex;

    if (functions == ZR_NULL || !functions->any ||
        !backend_aot_llvm_scalar_call_site(&caller->instructionsList[instructionIndex], &site)) {
        return ZR_NULL;
    }
    flatIndex = backend_aot_resolve_callable_slot_function_index_before_instruction(
            table, state, caller, instructionIndex, site.callee);
    if (flatIndex >= functions->count || !functions->functions[flatIndex].eligible ||
        functions->functions[flatIndex].function->parameterCount != site.argumentCount) {
        return ZR_NULL;
    }
    *outFlatIndex = flatIndex;
    return &functions->functions[flatIndex];
}

/* ---- Writing them ---- */

typedef struct SZrScalarWriter {
    FILE *file;
    const SZrAotLlvmScalarFunctions *functions;
    const SZrFunction *function;
    TZrUInt32 temps;
} SZrScalarWriter;

static void write_load(SZrScalarWriter *writer, TZrUInt32 slot, TZrUInt8 type, TZrChar *text, TZrSize textSize) {
    TZrUInt32 temp = writer->temps++;
    fprintf(writer->file, "  %%t%u = load %s, ptr %%s%u, align 8\n", temp,
            type == ZR_AOT_LLVM_SCALAR_FLOAT ? "double" : "i64", slot);
    snprintf(text, textSize, "%%t%u", temp);
}

static void write_store(SZrScalarWriter *writer, TZrUInt32 slot, TZrUInt8 type, const TZrChar *text) {
    fprintf(writer->file, "  store %s %s, ptr %%s%u, align 8\n", type == ZR_AOT_LLVM_SCALAR_FLOAT ? "double" : "i64",
            text, slot);
}

static void write_store_temp(SZrScalarWriter *writer, TZrUInt32 slot, TZrUInt8 type, TZrUInt32 temp) {
    TZrChar text[32];
    snprintf(text, sizeof(text), "%%t%u", temp);
    write_store(writer, slot, type, text);
}

static void constant_text(const SZrTypeValue *constant, TZrChar *text, TZrSize textSize) {
    if (constant->type == ZR_VALUE_TYPE_DOUBLE) {
        snprintf(text, textSize, "0x%016" PRIX64, (uint64_t)constant->value.nativeObject.nativeUInt64);
    } else if (constant->type == ZR_VALUE_TYPE_BOOL) {
        snprintf(text, textSize, "%u", constant->value.nativeObject.nativeBool ? 1u : 0u);
    } else {
        snprintf(text, textSize, "%" PRId64, (int64_t)constant->value.nativeObject.nativeInt64);
    }
}

static void write_constant(SZrScalarWriter *writer, TZrUInt32 slot, TZrUInt32 index) {
    const SZrTypeValue *constant = scalar_constant(writer->function, index);
    TZrChar text[32];

    if (constant == ZR_NULL || scalar_type_of(constant->type) == ZR_AOT_LLVM_SCALAR_OTHER) return;
    constant_text(constant, text, sizeof(text));
    write_store(writer, slot, scalar_type_of(constant->type), text);
}

/* Continues when the condition holds; otherwise the scalar version gives up. */
static void write_require(SZrScalarWriter *writer, TZrUInt32 condition) {
    TZrUInt32 label = writer->temps++;
    fprintf(writer->file, "  br i1 %%t%u, label %%b%u, label %%give_up\nb%u:\n", condition, label, label);
}

static void write_no_overflow(SZrScalarWriter *writer, TZrBool subtract, const TZrChar *left, const TZrChar *right,
                              TZrUInt32 result) {
    TZrUInt32 first = writer->temps++;
    TZrUInt32 second = writer->temps++;
    TZrUInt32 both = writer->temps++;
    TZrUInt32 safe = writer->temps++;

    fprintf(writer->file, "  %%t%u = xor i64 %%t%u, %s\n", first, result, left);
    if (subtract) fprintf(writer->file, "  %%t%u = xor i64 %s, %s\n", second, left, right);
    else fprintf(writer->file, "  %%t%u = xor i64 %%t%u, %s\n", second, result, right);
    fprintf(writer->file, "  %%t%u = and i64 %%t%u, %%t%u\n  %%t%u = icmp sge i64 %%t%u, 0\n", both, first, second,
            safe, both);
    write_require(writer, safe);
}

/* Two 32-bit factors cannot overflow. Otherwise dividing the product by the left factor must give the right one.
 * That division is safe unless the left factor is 0 or -1, which is rare enough here to give up. */
static void write_product_check(SZrScalarWriter *writer, const TZrChar *left, const TZrChar *right,
                                TZrUInt32 result) {
    TZrUInt32 temp = writer->temps;

    writer->temps += 12u;
    fprintf(writer->file,
            "  %%t%u = trunc i64 %s to i32\n  %%t%u = sext i32 %%t%u to i64\n  %%t%u = icmp eq i64 %%t%u, %s\n"
            "  %%t%u = add i64 %s, 0\n  %%t%u = trunc i64 %%t%u to i32\n  %%t%u = sext i32 %%t%u to i64\n"
            "  %%t%u = icmp eq i64 %%t%u, %%t%u\n  %%t%u = and i1 %%t%u, %%t%u\n"
            "  br i1 %%t%u, label %%b%u, label %%b%u\nb%u:\n",
            temp, left, temp + 1u, temp, temp + 2u, temp + 1u, left, temp + 3u, right, temp + 4u, temp + 3u,
            temp + 5u, temp + 4u, temp + 6u, temp + 5u, temp + 3u, temp + 7u, temp + 2u, temp + 6u, temp + 7u,
            temp + 11u, temp + 8u, temp + 8u);
    fprintf(writer->file, "  %%t%u = add i64 %s, 1\n  %%t%u = icmp ugt i64 %%t%u, 1\n", temp + 8u, left, temp + 9u,
            temp + 8u);
    write_require(writer, temp + 9u);
    {
        TZrUInt32 quotient = writer->temps++;
        TZrUInt32 same = writer->temps++;
        fprintf(writer->file,
                "  %%t%u = sdiv i64 %%t%u, %s\n  %%t%u = icmp eq i64 %%t%u, %s\n"
                "  br i1 %%t%u, label %%b%u, label %%give_up\nb%u:\n",
                quotient, result, left, same, quotient, right, same, temp + 11u, temp + 11u);
    }
}

static void write_arithmetic(SZrScalarWriter *writer, const SZrScalarStep *step) {
    TZrBool isFloat = (TZrBool)(step->operandType == ZR_AOT_LLVM_SCALAR_FLOAT);
    TZrChar left[32];
    TZrChar right[32];
    TZrUInt32 result;

    write_load(writer, step->left, step->operandType, left, sizeof(left));
    if (step->rightIsConstant) constant_text(scalar_constant(writer->function, step->right), right, sizeof(right));
    else write_load(writer, step->right, step->operandType, right, sizeof(right));
    if (step->kind == SCALAR_DIVIDE && !step->rightIsConstant) {
        TZrUInt32 positive = writer->temps++;
        fprintf(writer->file, "  %%t%u = icmp sgt i64 %s, 0\n", positive, right);
        write_require(writer, positive);
    }
    result = writer->temps++;
    if (step->kind == SCALAR_COMPARE) {
        TZrUInt32 bit = result;
        result = writer->temps++;
        fprintf(writer->file, "  %%t%u = %s %s %s %s, %s\n  %%t%u = zext i1 %%t%u to i64\n", bit,
                isFloat ? "fcmp" : "icmp", step->operation, isFloat ? "double" : "i64", left, right, result, bit);
        write_store_temp(writer, step->destination, ZR_AOT_LLVM_SCALAR_BOOL, result);
        return;
    }
    fprintf(writer->file, "  %%t%u = %s %s %s, %s\n", result, step->operation, isFloat ? "double" : "i64", left, right);
    if (step->kind == SCALAR_ADD || step->kind == SCALAR_SUB) {
        write_no_overflow(writer, (TZrBool)(step->kind == SCALAR_SUB), left, right, result);
    } else if (step->kind == SCALAR_MUL) {
        write_product_check(writer, left, right, result);
    }
    if (step->modulus != SCALAR_NO_SLOT) {
        TZrUInt32 remainder = writer->temps++;
        constant_text(scalar_constant(writer->function, step->modulus), right, sizeof(right));
        fprintf(writer->file, "  %%t%u = srem i64 %%t%u, %s\n", remainder, result, right);
        result = remainder;
    }
    write_store_temp(writer, step->destination, step->operandType, result);
}

static void write_unary(SZrScalarWriter *writer, const SZrScalarStep *step) {
    TZrChar value[32];
    TZrUInt32 result;

    write_load(writer, step->left, step->operandType, value, sizeof(value));
    result = writer->temps++;
    if (step->kind == SCALAR_TO_FLOAT) {
        fprintf(writer->file, "  %%t%u = sitofp i64 %s to double\n", result, value);
        write_store_temp(writer, step->destination, ZR_AOT_LLVM_SCALAR_FLOAT, result);
        return;
    }
    if (step->kind == SCALAR_NOT) {
        fprintf(writer->file, "  %%t%u = xor i64 %s, 1\n", result, value);
    } else {
        fprintf(writer->file, "  %%t%u = sub i64 0, %s\n", result, value);
        write_no_overflow(writer, ZR_TRUE, "0", value, result);
    }
    write_store_temp(writer, step->destination, step->operandType, result);
}

static void write_scalar_branch(SZrScalarWriter *writer, const SZrScalarStep *step, TZrUInt32 index) {
    TZrChar left[32];
    TZrChar right[32];
    TZrUInt32 taken;

    write_load(writer, step->left, step->operandType, left, sizeof(left));
    if (step->kind == SCALAR_JUMP_IF_FALSE) snprintf(right, sizeof(right), "0");
    else if (step->rightIsConstant) constant_text(scalar_constant(writer->function, step->right), right, sizeof(right));
    else write_load(writer, step->right, step->operandType, right, sizeof(right));
    taken = writer->temps++;
    fprintf(writer->file, "  %%t%u = icmp %s i64 %s, %s\n  br i1 %%t%u, label %%i%u, label %%i%u\n", taken,
            step->kind == SCALAR_JUMP_IF_FALSE ? "eq" : step->operation, left, right, taken, (unsigned)step->target,
            index + 1u);
}

static void write_scalar_function_call(SZrScalarWriter *writer, TZrUInt32 calleeIndex,
                                       const SZrAotLlvmScalarCallSite *site) {
    TZrChar arguments[ZR_AOT_LLVM_SCALAR_MAX_PARAMETERS][32];
    TZrUInt32 result;
    TZrUInt32 failed;
    TZrUInt32 fine;

    /* Every value travels as 64 bits. */
    for (TZrUInt32 index = 0u; index < site->argumentCount; index++) {
        write_load(writer, site->callee + 1u + index, ZR_AOT_LLVM_SCALAR_INT, arguments[index], sizeof(arguments[index]));
    }
    result = writer->temps++;
    failed = writer->temps++;
    fine = writer->temps++;
    fprintf(writer->file, "  %%t%u = call i64 @zr_aot_scalar_fn_%u(ptr %%run, i64 %%left", result, calleeIndex);
    for (TZrUInt32 index = 0u; index < site->argumentCount; index++) fprintf(writer->file, ", i64 %s", arguments[index]);
    fprintf(writer->file, ")\n  %%t%u = load i32, ptr %%run, align 4\n  %%t%u = icmp eq i32 %%t%u, 0\n", failed, fine,
            failed);
    write_require(writer, fine);
    if (site->isTail) fprintf(writer->file, "  ret i64 %%t%u\n", result);
    else write_store_temp(writer, site->destination, ZR_AOT_LLVM_SCALAR_INT, result);
}

/* Gives up when a debugger has set a hook. */
static void write_poll(SZrScalarWriter *writer) {
    TZrUInt32 pointerSize = backend_aot_llvm_target_layout()->pointerSize;
    TZrUInt32 temp = writer->temps;

    writer->temps += 14u;
    fprintf(writer->file,
            "  %%t%u = getelementptr %%ZrAotScalarRun, ptr %%run, i32 0, i32 1\n"
            "  %%t%u = load i32, ptr %%t%u, align 4\n  %%t%u = sub i32 %%t%u, 1\n  store i32 %%t%u, ptr %%t%u, align 4\n"
            "  %%t%u = icmp eq i32 %%t%u, 0\n  br i1 %%t%u, label %%b%u, label %%b%u\nb%u:\n"
            "  store i32 %u, ptr %%t%u, align 4\n",
            temp, temp + 1u, temp, temp + 2u, temp + 1u, temp + 2u, temp, temp + 3u, temp + 2u, temp + 3u, temp + 4u,
            temp + 13u, temp + 4u, ZR_AOT_LLVM_SCALAR_POLL_INTERVAL, temp);
    fprintf(writer->file,
            "  %%t%u = getelementptr %%ZrAotScalarRun, ptr %%run, i32 0, i32 2\n  %%t%u = load ptr, ptr %%t%u, align %u\n"
            "  %%t%u = getelementptr %%ZrAotScalarRun, ptr %%run, i32 0, i32 3\n  %%t%u = load ptr, ptr %%t%u, align %u\n"
            "  call void @ZrLibrary_AotRuntime_SafePoint(ptr %%t%u, ptr %%t%u)\n",
            temp + 4u, temp + 5u, temp + 4u, pointerSize, temp + 6u, temp + 7u, temp + 6u, pointerSize, temp + 5u,
            temp + 7u);
    fprintf(writer->file,
            "  %%t%u = getelementptr %%ZrAotGeneratedFrame, ptr %%t%u, i32 0, i32 %u\n  %%t%u = load ptr, ptr %%t%u, align %u\n"
            "  %%t%u = load volatile i32, ptr %%t%u, align 4\n  %%t%u = and i32 %%t%u, %u\n  %%t%u = icmp eq i32 %%t%u, 0\n"
            "  br i1 %%t%u, label %%b%u, label %%give_up\nb%u:\n",
            temp + 8u, temp + 7u, ZR_AOT_LLVM_FRAME_STEP_SIGNAL_FIELD, temp + 9u, temp + 8u, pointerSize, temp + 10u,
            temp + 9u, temp + 11u, temp + 10u, ZR_AOT_LLVM_SCALAR_HOOKS, temp + 12u, temp + 11u, temp + 12u,
            temp + 13u, temp + 13u);
}

static void write_step(SZrScalarWriter *writer, const SZrAotLlvmScalarFunction *self, TZrUInt32 index,
                       const TZrUInt8 *types) {
    SZrAotLlvmScalarCallSite site;
    SZrScalarStep step;
    TZrChar value[32];

    decode(&writer->function->instructionsList[index], index, &step);
    if (step.copyFrom != SCALAR_NO_SLOT && types[step.copyFrom] != ZR_AOT_LLVM_SCALAR_OTHER) {
        write_load(writer, step.copyFrom, types[step.copyFrom], value, sizeof(value));
        write_store(writer, step.copyTo, types[step.copyFrom], value);
    }
    if (step.constantTo != SCALAR_NO_SLOT) write_constant(writer, step.constantTo, step.right);
    switch (step.kind) {
        case SCALAR_COPY:
            if (types[step.left] != ZR_AOT_LLVM_SCALAR_OTHER) {
                write_load(writer, step.left, types[step.left], value, sizeof(value));
                write_store(writer, step.destination, types[step.left], value);
            }
            break;
        case SCALAR_CONSTANT: write_constant(writer, step.destination, step.right); break;
        case SCALAR_FORGET: break;
        case SCALAR_NOT:
        case SCALAR_NEGATE:
        case SCALAR_TO_FLOAT: write_unary(writer, &step); break;
        case SCALAR_JUMP: fprintf(writer->file, "  br label %%i%u\n", (unsigned)step.target); return;
        case SCALAR_JUMP_IF_FALSE:
        case SCALAR_JUMP_COMPARE: write_scalar_branch(writer, &step, index); return;
        case SCALAR_RETURN:
            write_load(writer, step.left, ZR_AOT_LLVM_SCALAR_INT, value, sizeof(value));
            fprintf(writer->file, "  ret i64 %s\n", value);
            return;
        case SCALAR_CALL:
            (void)backend_aot_llvm_scalar_call_site(&writer->function->instructionsList[index], &site);
            write_scalar_function_call(writer, self->callees[index], &site);
            if (site.isTail) return;
            break;
        default: write_arithmetic(writer, &step); break;
    }
    fprintf(writer->file, "  br label %%i%u\n", index + 1u);
}

static TZrBool write_scalar_function(FILE *file, const SZrAotLlvmScalarFunctions *functions, TZrUInt32 flatIndex) {
    const SZrAotLlvmScalarFunction *self = &functions->functions[flatIndex];
    const SZrFunction *function = self->function;
    SZrScalarWriter writer = {file, functions, function, 0u};
    SZrAotLlvmSafepoints safepoints;
    SZrScalarFlow flow;
    TZrBool ready = backend_aot_llvm_safepoints_init(&safepoints, function);

    if (!flow_run(&flow, functions, self)) ready = ZR_FALSE;
    if (ready) {
        fprintf(file, "define internal i64 @zr_aot_scalar_fn_%u(ptr %%run, i64 %%room", flatIndex);
        for (TZrUInt32 slot = 0u; slot < function->parameterCount; slot++) fprintf(file, ", i64 %%a%u", slot);
        fprintf(file, ") {\nentry:\n");
        for (TZrUInt32 slot = 0u; slot < function->stackSize; slot++) {
            fprintf(file, "  %%s%u = alloca i64, align 8\n", slot);
        }
        for (TZrUInt32 slot = 0u; slot < function->parameterCount; slot++) {
            fprintf(file, "  store i64 %%a%u, ptr %%s%u, align 8\n", slot, slot);
        }
        if (self->hasCalls) {
            TZrUInt32 fits = writer.temps++;
            fprintf(file, "  %%left = sub i64 %%room, %u\n  %%t%u = icmp sge i64 %%left, 0\n",
                    256u + 8u * function->stackSize + 32u * function->instructionsLength, fits);
            write_require(&writer, fits);
            write_poll(&writer);
        }
        fprintf(file, "  br label %%i0\n");
        for (TZrUInt32 index = 0u; index < function->instructionsLength; index++) {
            if (!flow.reached[index]) continue;
            fprintf(file, "i%u:\n", index);
            if (safepoints.loopHeaders[index]) write_poll(&writer);
            write_step(&writer, self, index, flow.types + (TZrSize)index * flow.slotCount);
        }
        fprintf(file, "give_up:\n  store i32 1, ptr %%run, align 4\n  ret i64 0\n}\n\n");
    }
    flow_free(&flow);
    backend_aot_llvm_safepoints_free(&safepoints);
    return ready;
}

TZrBool backend_aot_llvm_write_scalar_functions(FILE *file, const SZrAotLlvmScalarFunctions *functions) {
    if (!functions->any) return ZR_TRUE;
    /* Whether it gave up, passes until the next poll, the state, and the frame of the ordinary caller. */
    fprintf(file, "%%ZrAotScalarRun = type { i32, i32, ptr, ptr }\n\n");
    for (TZrUInt32 index = 0u; index < functions->count; index++) {
        if (functions->functions[index].eligible && !write_scalar_function(file, functions, index)) return ZR_FALSE;
    }
    return ZR_TRUE;
}
