/* AOTIR lowered straight to machine code and executed in process. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zr_vm_core/aot_ir_machine.h"
#include "zr_vm_core/machine_code.h"

#define I64_TYPE 17u
#define LIMIT 64u

/* A one-function module built in program order; block predecessors are derived. */
typedef struct Program {
    SZrAotIrModule module;
    SZrAotIrFunction function;
    SZrAotIrBlock blocks[LIMIT];
    SZrAotIrInstruction instructions[LIMIT];
    SZrExecIrConstant constants[LIMIT];
    SZrAotIrPhiIncoming incoming[LIMIT];
    TZrUInt32 results[LIMIT];
    TZrUInt32 operands[LIMIT];
    TZrUInt32 edges[2u * LIMIT];
} Program;

static void contract(SZrExecutionContract *value, TZrMetadataToken token, TZrUInt64 signature, TZrUInt64 layout) {
    memset(value, 0, sizeof(*value));
    value->schemaVersion = ZR_EXECUTION_CONTRACT_SCHEMA_VERSION;
    value->abiVersion = ZR_EXECUTION_CONTRACT_ABI_VERSION;
    value->logicalVersion = ZR_EXECUTION_CONTRACT_LOGICAL_VERSION;
    value->generation = 1u;
    value->targetToken = token;
    value->moduleHash = 33u;
    value->signatureHash = signature;
    value->layoutHash = layout;
}

static void begin(Program *p) {
    memset(p, 0, sizeof(*p));
    p->function.id = 1u;
    p->function.functionToken = 7u;
    p->function.signatureHash = 11u;
    p->function.callableAbi.kind = ZR_AOT_IR_CALLABLE_ABI_NOARGS_I64;
    p->function.callableAbi.returnTypeToken = I64_TYPE;
    p->function.frameLayout.frameByteSize = 16u;
    p->function.frameLayout.frameByteAlign = 8u;
    p->function.frameLayout.layoutHash = 22u;
    contract(&p->function.contract, 7u, 11u, 22u);
    contract(&p->module.contract, 0u, 44u, 55u);
    p->module.schemaVersion = ZR_AOT_IR_SCHEMA_VERSION;
    p->module.moduleHash = 33u;
    p->module.target.abiVersion = ZR_AOT_IR_TARGET_ABI_VERSION;
    p->module.target.pointerSize = (TZrUInt32)sizeof(void *);
    p->module.target.targetTripleHash = 67u;
    p->module.target.abiHash = 66u;
}

/* Block ids are 10, 20, 30, ... in creation order. */
static void block(Program *p) {
    SZrAotIrBlock *b = &p->blocks[p->function.blockCount++];
    b->id = p->function.blockCount * 10u;
    b->flags = p->function.blockCount == 1u ? ZR_EXEC_IR_BLOCK_FLAG_ENTRY : 0u;
    b->instructions.offset = p->function.instructionCount;
}

static SZrAotIrInstruction *emit(Program *p, TZrUInt32 opcode, TZrUInt32 type, TZrUInt32 result, TZrUInt32 operandCount,
                                 TZrUInt32 a, TZrUInt32 b) {
    SZrAotIrInstruction *in = &p->instructions[p->function.instructionCount++];
    SZrAotIrBlock *owner = &p->blocks[p->function.blockCount - 1u];
    in->id = 100u + p->function.instructionCount;
    in->opcode = opcode;
    in->typeToken = type;
    in->results.offset = p->function.resultCount;
    in->operands.offset = p->function.operandCount;
    in->successors.offset = p->function.successorCount;
    if (result != 0u) {
        in->results.count = 1u;
        p->results[p->function.resultCount++] = result;
    }
    in->operands.count = operandCount;
    if (operandCount > 0u) p->operands[p->function.operandCount++] = a;
    if (operandCount > 1u) p->operands[p->function.operandCount++] = b;
    if (opcode == ZR_EXEC_IR_OPCODE_DIV) {
        in->flags = ZR_EXEC_IR_FLAG_MAY_THROW;
        in->effectIn = in->id;
        in->effectOut = in->id + 1u;
    }
    owner->instructions.count++;
    owner->terminatorInstructionId = in->id;
    return in;
}

static void constant(Program *p, TZrUInt32 result, TZrInt64 value) {
    SZrExecIrConstant *slot = &p->constants[p->module.constantCount];
    slot->typeToken = I64_TYPE;
    slot->bits = (TZrUInt64)value;
    emit(p, ZR_EXEC_IR_OPCODE_CONSTANT, I64_TYPE, result, 0u, 0u, 0u)->layoutId = p->module.constantCount++;
}

static void binary(Program *p, TZrUInt32 opcode, TZrUInt32 result, TZrUInt32 a, TZrUInt32 b) {
    emit(p, opcode, I64_TYPE, result, 2u, a, b);
}

static void phi(Program *p, TZrUInt32 result, TZrUInt32 count, const SZrAotIrPhiIncoming *incoming) {
    SZrAotIrInstruction *in = emit(p, ZR_EXEC_IR_OPCODE_PHI, I64_TYPE, result, 0u, 0u, 0u);
    in->phiIncoming.offset = p->function.phiIncomingCount;
    in->phiIncoming.count = count;
    memcpy(&p->incoming[p->function.phiIncomingCount], incoming, count * sizeof(*incoming));
    p->function.phiIncomingCount += count;
}

static void jump(Program *p, TZrUInt32 opcode, TZrUInt32 operand, TZrUInt32 count, const TZrUInt32 *targets) {
    SZrAotIrInstruction *in = emit(p, opcode, 0u, 0u, operand != 0u ? 1u : 0u, operand, 0u);
    SZrAotIrBlock *owner = &p->blocks[p->function.blockCount - 1u];
    in->successors.count = count;
    memcpy(&p->edges[p->function.successorCount], targets, count * sizeof(*targets));
    owner->successors = in->successors;
    p->function.successorCount += count;
}

static void ret(Program *p, TZrUInt32 value) {
    emit(p, ZR_EXEC_IR_OPCODE_RETURN, I64_TYPE, 0u, 1u, value, 0u);
}

static void finish(Program *p) {
    SZrAotIrFunction *f = &p->function;
    const TZrUInt32 forward = f->successorCount;
    for (TZrUInt32 i = 0u; i < f->blockCount; ++i) {
        p->blocks[i].predecessors.offset = f->successorCount;
        for (TZrUInt32 j = 0u; j < f->blockCount; ++j) {
            for (TZrUInt32 k = 0u; k < p->blocks[j].successors.count; ++k) {
                if (p->edges[p->blocks[j].successors.offset + k] != p->blocks[i].id) continue;
                p->edges[f->successorCount++] = p->blocks[j].id;
                p->blocks[i].predecessors.count++;
            }
        }
        if (p->blocks[i].successors.count == 0u) p->blocks[i].successors.offset = forward;
    }
    f->blocks = p->blocks;
    f->instructions = p->instructions;
    f->operandPool = p->operands;
    f->resultPool = p->results;
    f->phiIncomingPool = f->phiIncomingCount != 0u ? p->incoming : ZR_NULL;
    f->successorPool = f->successorCount != 0u ? p->edges : ZR_NULL;
    p->module.constantPool = p->constants;
    p->module.functions = f;
    p->module.functionCount = 1u;
}

typedef struct Outcome {
    TZrInt32 completed;
    TZrInt64 value;
} Outcome;

static EZrAotIrStatus lower(const Program *p, SZrMirModule *machine, SZrAotIrDiagnostic *diagnostic) {
    memset(machine, 0, sizeof(*machine));
    memset(diagnostic, 0, sizeof(*diagnostic));
    return ZrCore_AotIr_LowerScalarToMachineIr(&p->module, 1u, "zr_aot_leaf", machine, diagnostic);
}

/* On hosts without an encoder the lowering is still checked, but not executed. */
static Outcome run(const Program *p) {
    static const TZrChar *const TARGETS[] = {"x86_64-unknown-linux-gnu", "aarch64-unknown-linux-gnu",
                                             "x86_64-pc-windows-msvc", "arm64-apple-darwin"};
    Outcome outcome = {-1, -77};
    SZrMirModule machine;
    SZrAotIrDiagnostic diagnostic;
    SZrMachineDiagnostic machineDiagnostic = {0};
    SZrMachineObject object = {0};
    SZrMachineExecutable *image = ZR_NULL;
    SZrMachineTarget target;
    EZrAotIrStatus status = lower(p, &machine, &diagnostic);

    if (status != ZR_AOT_IR_OK) {
        fprintf(stderr, "lowering: %s at %u (expected %llu, actual %llu)\n", ZrCore_AotIr_StatusName(status),
                (unsigned)diagnostic.instructionId, (unsigned long long)diagnostic.expected,
                (unsigned long long)diagnostic.actual);
        abort();
    }
    for (size_t i = 0u; i < sizeof(TARGETS) / sizeof(TARGETS[0]); ++i) {
        assert(ZrCore_MachineTarget_FromTriple(TARGETS[i], &target));
        assert(ZrCore_MachineCode_Compile(&machine, &target, &object, &machineDiagnostic) == ZR_MACHINE_OK);
        ZrCore_MachineObject_Free(&object);
    }
    if (ZrCore_MachineTarget_Host(&target)) {
        FZrAotIrInt64Entry entry;
        assert(ZrCore_MachineCode_Compile(&machine, &target, &object, &machineDiagnostic) == ZR_MACHINE_OK);
        assert(ZrCore_MachineExecutable_Load(&object, ZR_NULL, ZR_NULL, &image, &machineDiagnostic) == ZR_MACHINE_OK);
        entry = (FZrAotIrInt64Entry)ZrCore_MachineExecutable_Find(image, "zr_aot_leaf");
        assert(entry != ZR_NULL);
        outcome.completed = entry(&outcome.value);
        ZrCore_MachineExecutable_Free(image);
        ZrCore_MachineObject_Free(&object);
    }
    ZrCore_MachineIr_Free(&machine);
    return outcome;
}

static void expect_value(const Program *p, TZrInt64 value) {
    Outcome outcome = run(p);
    if (outcome.completed == -1) return;
    if (outcome.completed != 1 || outcome.value != value) {
        fprintf(stderr, "expected %lld, got %lld (completed %d)\n", (long long)value, (long long)outcome.value,
                (int)outcome.completed);
        abort();
    }
}

static void expect_fault(const Program *p) {
    Outcome outcome = run(p);
    assert(outcome.completed == -1 || (outcome.completed == 0 && outcome.value == -77));
}

static void arithmetic_program(Program *p, TZrUInt32 opcode, TZrInt64 a, TZrInt64 b) {
    begin(p);
    block(p);
    constant(p, 5u, a);
    constant(p, 9u, b);
    if (opcode == ZR_EXEC_IR_OPCODE_NEG) emit(p, opcode, I64_TYPE, 3u, 1u, 5u, 0u);
    else binary(p, opcode, 3u, 5u, 9u);
    ret(p, 3u);
    finish(p);
}

static void test_checked_arithmetic(void) {
    static const struct {
        TZrUInt32 opcode;
        TZrInt64 a, b;
        int faults;
        TZrInt64 value;
    } CASES[] = {
            {ZR_EXEC_IR_OPCODE_ADD, 40, 2, 0, 42},
            {ZR_EXEC_IR_OPCODE_ADD, INT64_MAX, 1, 1, 0},
            {ZR_EXEC_IR_OPCODE_ADD, INT64_MIN, -1, 1, 0},
            {ZR_EXEC_IR_OPCODE_ADD, INT64_MIN, INT64_MAX, 0, -1},
            {ZR_EXEC_IR_OPCODE_SUB, 2, 44, 0, -42},
            {ZR_EXEC_IR_OPCODE_SUB, INT64_MIN, 1, 1, 0},
            {ZR_EXEC_IR_OPCODE_SUB, -1, INT64_MIN, 0, INT64_MAX},
            {ZR_EXEC_IR_OPCODE_SUB, 0, INT64_MIN, 1, 0},
            {ZR_EXEC_IR_OPCODE_MUL, -6, 7, 0, -42},
            {ZR_EXEC_IR_OPCODE_MUL, INT64_MIN, -1, 1, 0},
            {ZR_EXEC_IR_OPCODE_MUL, INT64_MIN, INT64_MIN, 1, 0},
            {ZR_EXEC_IR_OPCODE_MUL, INT64_C(4294967296), INT64_C(2147483648), 1, 0},
            {ZR_EXEC_IR_OPCODE_MUL, INT64_C(-4294967296), INT64_C(2147483648), 0, INT64_MIN},
            {ZR_EXEC_IR_OPCODE_DIV, -43, 2, 0, -21},
            {ZR_EXEC_IR_OPCODE_DIV, 43, 0, 1, 0},
            {ZR_EXEC_IR_OPCODE_DIV, INT64_MIN, -1, 1, 0},
            {ZR_EXEC_IR_OPCODE_DIV, INT64_MIN, 1, 0, INT64_MIN},
            {ZR_EXEC_IR_OPCODE_DIV, 7, -1, 0, -7},
            {ZR_EXEC_IR_OPCODE_NEG, 42, 0, 0, -42},
            {ZR_EXEC_IR_OPCODE_NEG, INT64_MIN, 0, 1, 0},
    };
    for (size_t i = 0u; i < sizeof(CASES) / sizeof(CASES[0]); ++i) {
        Program p;
        arithmetic_program(&p, CASES[i].opcode, CASES[i].a, CASES[i].b);
        if (CASES[i].faults) expect_fault(&p);
        else expect_value(&p, CASES[i].value);
    }
}

static void test_comparisons_select_a_successor(void) {
    static const TZrInt64 PAIRS[][2] = {{1, 2}, {2, 1}, {-3, -3}, {INT64_MIN, INT64_MAX}, {0, -1}};
    static const TZrUInt32 TARGETS[2] = {20u, 30u};
    for (TZrUInt32 kind = ZR_EXEC_IR_COMPARE_KIND_EQUAL; kind <= ZR_EXEC_IR_COMPARE_KIND_NOT_EQUAL; ++kind) {
        for (size_t i = 0u; i < sizeof(PAIRS) / sizeof(PAIRS[0]); ++i) {
            const TZrInt64 a = PAIRS[i][0], b = PAIRS[i][1];
            const int expected = kind == ZR_EXEC_IR_COMPARE_KIND_EQUAL           ? a == b
                                 : kind == ZR_EXEC_IR_COMPARE_KIND_LESS          ? a < b
                                 : kind == ZR_EXEC_IR_COMPARE_KIND_LESS_EQUAL    ? a <= b
                                 : kind == ZR_EXEC_IR_COMPARE_KIND_GREATER       ? a > b
                                 : kind == ZR_EXEC_IR_COMPARE_KIND_GREATER_EQUAL ? a >= b
                                                                                 : a != b;
            Program p;
            begin(&p);
            block(&p);
            constant(&p, 1u, a);
            constant(&p, 2u, b);
            emit(&p, ZR_EXEC_IR_OPCODE_COMPARE, kind, 3u, 2u, 1u, 2u);
            jump(&p, ZR_EXEC_IR_OPCODE_CONDITIONAL_BRANCH, 3u, 2u, TARGETS);
            block(&p);
            constant(&p, 4u, 101);
            ret(&p, 4u);
            block(&p);
            constant(&p, 5u, -202);
            ret(&p, 5u);
            finish(&p);
            expect_value(&p, expected ? 101 : -202);
        }
    }
}

/* accumulator = accumulator op i for i in 1..count, with both values in phis */
static void loop_program(Program *p, TZrUInt32 opcode, TZrInt64 start, TZrInt64 count) {
    static const TZrUInt32 HEAD[1] = {20u}, SPLIT[2] = {30u, 40u};
    const SZrAotIrPhiIncoming index[2] = {{10u, 2u}, {30u, 7u}}, total[2] = {{10u, 1u}, {30u, 8u}};
    begin(p);
    block(p);
    constant(p, 1u, start);
    constant(p, 2u, 1);
    constant(p, 3u, count);
    jump(p, ZR_EXEC_IR_OPCODE_BRANCH, 0u, 1u, HEAD);
    block(p);
    phi(p, 4u, 2u, index);
    phi(p, 5u, 2u, total);
    emit(p, ZR_EXEC_IR_OPCODE_COMPARE, ZR_EXEC_IR_COMPARE_KIND_LESS_EQUAL, 6u, 2u, 4u, 3u);
    jump(p, ZR_EXEC_IR_OPCODE_CONDITIONAL_BRANCH, 6u, 2u, SPLIT);
    block(p);
    binary(p, opcode, 8u, 5u, 4u);
    binary(p, ZR_EXEC_IR_OPCODE_ADD, 7u, 4u, 2u);
    jump(p, ZR_EXEC_IR_OPCODE_BRANCH, 0u, 1u, HEAD);
    block(p);
    ret(p, 5u);
    finish(p);
}

static void test_loops(void) {
    Program p;
    loop_program(&p, ZR_EXEC_IR_OPCODE_ADD, 0, 1000);
    expect_value(&p, 500500);
    loop_program(&p, ZR_EXEC_IR_OPCODE_MUL, 1, 20);
    expect_value(&p, INT64_C(2432902008176640000));
    loop_program(&p, ZR_EXEC_IR_OPCODE_MUL, 1, 21);
    expect_fault(&p);
    loop_program(&p, ZR_EXEC_IR_OPCODE_ADD, 9, 0);
    expect_value(&p, 9);
}

/* Two phis that exchange their values: sequential copies would lose one of them. */
static void test_phis_are_parallel(void) {
    static const TZrUInt32 HEAD[1] = {20u}, SPLIT[2] = {20u, 30u};
    const SZrAotIrPhiIncoming left[2] = {{10u, 1u}, {20u, 6u}}, right[2] = {{10u, 2u}, {20u, 5u}},
                              count[2] = {{10u, 3u}, {20u, 8u}};
    Program p;
    begin(&p);
    block(&p);
    constant(&p, 1u, 100);
    constant(&p, 2u, 1);
    constant(&p, 3u, 3);
    constant(&p, 4u, 1);
    jump(&p, ZR_EXEC_IR_OPCODE_BRANCH, 0u, 1u, HEAD);
    block(&p);
    phi(&p, 5u, 2u, left);
    phi(&p, 6u, 2u, right);
    phi(&p, 7u, 2u, count);
    binary(&p, ZR_EXEC_IR_OPCODE_SUB, 8u, 7u, 4u);
    jump(&p, ZR_EXEC_IR_OPCODE_CONDITIONAL_BRANCH, 8u, 2u, SPLIT);
    block(&p);
    binary(&p, ZR_EXEC_IR_OPCODE_SUB, 9u, 5u, 6u);
    ret(&p, 9u);
    finish(&p);
    expect_value(&p, 99); /* two exchanges restore the order */
    p.constants[2].bits = 2u;
    expect_value(&p, -99);
}

static void test_switch(void) {
    static const TZrUInt32 TARGETS[3] = {20u, 30u, 40u};
    static const TZrInt64 SELECTORS[][2] = {{0, 7}, {1, 8}, {2, 9}, {3, 9}, {-1, 9}, {INT64_C(4294967296), 9}};
    for (size_t i = 0u; i < sizeof(SELECTORS) / sizeof(SELECTORS[0]); ++i) {
        Program p;
        begin(&p);
        block(&p);
        constant(&p, 1u, SELECTORS[i][0]);
        jump(&p, ZR_EXEC_IR_OPCODE_SWITCH, 1u, 3u, TARGETS);
        for (TZrUInt32 k = 0u; k < 3u; ++k) {
            block(&p);
            constant(&p, 2u + k, 7 + (TZrInt64)k);
            ret(&p, 2u + k);
        }
        finish(&p);
        expect_value(&p, SELECTORS[i][1]);
    }
}

static void expect_rejected(const Program *p, EZrAotIrStatus expected, TZrUInt32 instructionId) {
    SZrMirModule machine;
    SZrAotIrDiagnostic diagnostic;
    EZrAotIrStatus status = lower(p, &machine, &diagnostic);
    if (status != expected || (instructionId != 0u && diagnostic.instructionId != instructionId)) {
        fprintf(stderr, "expected %s at %u, got %s at %u\n", ZrCore_AotIr_StatusName(expected), (unsigned)instructionId,
                ZrCore_AotIr_StatusName(status), (unsigned)diagnostic.instructionId);
        abort();
    }
    assert(diagnostic.status == status);
    ZrCore_MachineIr_Free(&machine);
}

static void test_runtime_semantics_are_rejected(void) {
    Program p;
    arithmetic_program(&p, ZR_EXEC_IR_OPCODE_ADD, 1, 2);
    p.instructions[2].opcode = ZR_EXEC_IR_OPCODE_ARITHMETIC;
    expect_rejected(&p, ZR_AOT_IR_UNSUPPORTED, p.instructions[2].id);
    arithmetic_program(&p, ZR_EXEC_IR_OPCODE_ADD, 1, 2);
    p.instructions[2].flags = ZR_EXEC_IR_FLAG_MAY_THROW | ZR_EXEC_IR_FLAG_DEBUG_POLL;
    expect_rejected(&p, ZR_AOT_IR_UNSUPPORTED, p.instructions[2].id);
    arithmetic_program(&p, ZR_EXEC_IR_OPCODE_ADD, 1, 2);
    p.constants[1].flags = 1u;
    expect_rejected(&p, ZR_AOT_IR_UNSUPPORTED, p.instructions[1].id);
    arithmetic_program(&p, ZR_EXEC_IR_OPCODE_ADD, 1, 2);
    p.function.contract.declaredEffects = ZR_EXECUTION_EFFECT_ALLOCATE;
    expect_rejected(&p, ZR_AOT_IR_UNSUPPORTED, 0u);
    arithmetic_program(&p, ZR_EXEC_IR_OPCODE_ADD, 1, 2);
    p.function.callableAbi.kind = ZR_AOT_IR_CALLABLE_ABI_UNKNOWN;
    p.function.callableAbi.returnTypeToken = 0u;
    expect_rejected(&p, ZR_AOT_IR_UNSUPPORTED, 0u);
    /* Value 9 is redefined. */
    arithmetic_program(&p, ZR_EXEC_IR_OPCODE_ADD, 1, 2);
    p.results[0] = 9u;
    expect_rejected(&p, ZR_AOT_IR_DUPLICATE_ID, 0u);
}

/* A value that only one path defines must not be readable where the paths meet. */
static void test_undominated_use_is_rejected(void) {
    static const TZrUInt32 SPLIT[2] = {20u, 30u}, JOIN[1] = {30u};
    Program p;
    begin(&p);
    block(&p);
    constant(&p, 1u, 1);
    jump(&p, ZR_EXEC_IR_OPCODE_CONDITIONAL_BRANCH, 1u, 2u, SPLIT);
    block(&p);
    constant(&p, 2u, 5);
    jump(&p, ZR_EXEC_IR_OPCODE_BRANCH, 0u, 1u, JOIN);
    block(&p);
    binary(&p, ZR_EXEC_IR_OPCODE_ADD, 3u, 1u, 2u);
    ret(&p, 3u);
    finish(&p);
    expect_rejected(&p, ZR_AOT_IR_INVALID_CFG, 0u);
}

int main(void) {
    test_checked_arithmetic();
    test_comparisons_select_a_successor();
    test_loops();
    test_phis_are_parallel();
    test_switch();
    test_runtime_semantics_are_rejected();
    test_undominated_use_is_rejected();
    puts("aot_ir_machine_code: all checks passed");
    return 0;
}
