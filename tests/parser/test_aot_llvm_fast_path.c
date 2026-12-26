/* Runs single instructions through the module writer and the in-tree machine code,
 * and checks the direct paths against the runtime helpers they stand in for. */
#include "unity.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness/path_support.h"
#include "harness/runtime_support.h"
#include "zr_vm_common/zr_instruction_conf.h"
#include "zr_vm_core/call_info.h"
#include "zr_vm_core/debug.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/integer.h"
#include "zr_vm_core/machine_code.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_library/aot_runtime.h"
#include "zr_vm_parser/writer.h"

#define SLOTS 8u
#define LEFT 1u
#define RIGHT 2u
#define DESTINATION 3u
#define NOT_TAKEN 4u
#define TAKEN 5u
#define NO_CONSTANT NULL

typedef TZrBool (*FHelper)(SZrState *, ZrAotGeneratedFrame *, TZrUInt32, TZrUInt32, TZrUInt32);
typedef TZrBool (*FBranchHelper)(SZrState *, ZrAotGeneratedFrame *, TZrUInt32, TZrUInt32, TZrBool *);
typedef TZrInt64 (*FNative)(SZrState *);

typedef enum { ANY = 0, ADDS, SUBTRACTS, MULTIPLIES, DIVIDES } EOverflow;

typedef struct {
    const char *name;
    EZrInstructionCode opcode;
    FHelper helper;
    EOverflow overflow;
} SBinaryCase;

typedef struct {
    const char *name;
    EZrInstructionCode opcode;
    FBranchHelper helper;
    TZrBool constant;
} SBranchCase;

static SZrState *gState;
static SZrFunction gFunction;
static ZrAotGeneratedFrame gFrame;
static TZrBool gStepped;
static TZrBool gFailed;
static TZrUInt32 gReturnedSlot;
/* The frame as the return instruction finds it. */
static ZrAotGeneratedFrame gReturnFrame;
/* The slots that the tested instruction may write, one bit each. */
static TZrUInt32 gWritable = 1u << DESTINATION;
static TZrUInt32 gPolls;
/* Poll calls in the module that compile() wrote last. */
static TZrUInt32 gWrittenPolls;
/* The poll that ends test_loops_poll's loop. */
static TZrUInt32 gLastPoll;

void setUp(void) {}
void tearDown(void) {}

static SZrTypeValue *slot(TZrUInt32 index) {
    return ZrCore_Stack_GetValue(gFrame.callInfo->functionBase.valuePointer + 1 + index);
}

static TZrBool begin_function(SZrState *state, TZrUInt32 index, ZrAotGeneratedFrame *frame) {
    TEST_ASSERT_EQUAL_PTR(gState, state);
    TEST_ASSERT_EQUAL_UINT32(0u, index);
    *frame = gFrame;
    return ZR_TRUE;
}

/* Stops at the first full step of the tested instruction, before its helper runs. */
static TZrBool begin_instruction(SZrState *state, ZrAotGeneratedFrame *frame, TZrUInt32 index, TZrUInt32 flags) {
    ZR_UNUSED_PARAMETER(state);
    ZR_UNUSED_PARAMETER(frame);
    ZR_UNUSED_PARAMETER(flags);
    if (index != 0u) return ZR_TRUE;
    gStepped = ZR_TRUE;
    return ZR_FALSE;
}

static TZrInt64 fail_function(SZrState *state, ZrAotGeneratedFrame *frame) {
    ZR_UNUSED_PARAMETER(state);
    ZR_UNUSED_PARAMETER(frame);
    gFailed = ZR_TRUE;
    return 0;
}

static TZrInt64 return_slot(SZrState *state, ZrAotGeneratedFrame *frame, TZrUInt32 source, TZrBool publish) {
    ZR_UNUSED_PARAMETER(state);
    ZR_UNUSED_PARAMETER(publish);
    gReturnFrame = *frame;
    gReturnedSlot = source;
    return 1;
}

static void safe_point(SZrState *state, ZrAotGeneratedFrame *frame) {
    TEST_ASSERT_EQUAL_PTR(gState, state);
    TEST_ASSERT_EQUAL_PTR(&gFunction, frame->function);
    gPolls++;
    if (gPolls == gLastPoll) ZrCore_Value_InitAsBool(gState, slot(DESTINATION), ZR_TRUE);
}

/* A step signal that sends every instruction to the helper. */
static const volatile TZrDebugSignal gEveryInstruction = ZR_DEBUG_HOOK_MASK_LINE;

static void unexpected(void) {
    fprintf(stderr, "a direct path called a runtime helper\n");
    abort();
}

/* The source slots of the copies left to the runtime, as decimal digits in call order. */
static TZrUInt32 gRuntimeCopies;

static TZrBool copy_stack(SZrState *state, ZrAotGeneratedFrame *frame, TZrUInt32 destination, TZrUInt32 source) {
    TEST_ASSERT_EQUAL_PTR(gState, state);
    TEST_ASSERT_EQUAL_PTR(&gFunction, frame->function);
    TEST_ASSERT_EQUAL_UINT32(DESTINATION + source, destination);
    gRuntimeCopies = gRuntimeCopies * 10u + source;
    return ZR_TRUE;
}

/* Ends a method call right after its operands were copied. */
static TZrBool find_member(SZrState *state, ZrAotGeneratedFrame *frame, TZrUInt32 destination, TZrUInt32 receiver,
                           TZrUInt32 cache) {
    ZR_UNUSED_PARAMETER(state);
    ZR_UNUSED_PARAMETER(frame);
    ZR_UNUSED_PARAMETER(cache);
    TEST_ASSERT_EQUAL_UINT32(DESTINATION, destination);
    TEST_ASSERT_EQUAL_UINT32(DESTINATION + 1u, receiver);
    return ZR_FALSE;
}

static TZrPtr resolve(const TZrChar *name, TZrPtr userData) {
    ZR_UNUSED_PARAMETER(userData);
    if (strcmp(name, "ZrLibrary_AotRuntime_CopyStack") == 0) return (TZrPtr)copy_stack;
    if (strcmp(name, "ZrLibrary_AotRuntime_GetMemberSlot") == 0) return (TZrPtr)find_member;
    if (strcmp(name, "ZrLibrary_AotRuntime_BeginGeneratedFunction") == 0) return (TZrPtr)begin_function;
    if (strcmp(name, "ZrLibrary_AotRuntime_BeginInstruction") == 0) return (TZrPtr)begin_instruction;
    if (strcmp(name, "ZrLibrary_AotRuntime_FailGeneratedFunction") == 0) return (TZrPtr)fail_function;
    if (strcmp(name, "ZrLibrary_AotRuntime_Return") == 0) return (TZrPtr)return_slot;
    if (strcmp(name, "ZrLibrary_AotRuntime_SafePoint") == 0) return (TZrPtr)safe_point;
    return (TZrPtr)unexpected;
}

static TZrInstruction make(EZrInstructionCode opcode, TZrUInt32 extra) {
    TZrInstruction instruction;
    memset(&instruction, 0, sizeof(instruction));
    instruction.instruction.operationCode = (TZrUInt16)opcode;
    instruction.instruction.operandExtra = (TZrUInt16)extra;
    return instruction;
}

/* The tested instruction, then one return for each way it can continue. */
static SZrMachineExecutable *compile(TZrInstruction tested, const SZrTypeValue *constant, FNative *native) {
    TZrInstruction code[3];
    SZrTypeValue constants[1];
    SZrMachineTarget host;
    SZrMachineDiagnostic diagnostic = {0};
    SZrMirModule module = {0};
    SZrMachineObject object = {0};
    SZrMachineExecutable *image = ZR_NULL;
    TZrChar path[ZR_TESTS_PATH_MAX];
    TZrSize length = 0u;
    char *text;
    char *internal;

    code[0] = tested;
    code[1] = make(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1u);
    code[1].instruction.operand.operand1[0] = NOT_TAKEN;
    code[2] = make(ZR_INSTRUCTION_ENUM(FUNCTION_RETURN), 1u);
    code[2].instruction.operand.operand1[0] = TAKEN;
    ZrCore_Value_ResetAsNull(&constants[0]);
    if (constant != NO_CONSTANT) constants[0] = *constant;
    gFunction.instructionsList = code;
    gFunction.instructionsLength = 3u;
    gFunction.constantValueList = constants;
    gFunction.constantValueLength = 1u;

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("aot_llvm_fast_path", "module", "one", ".ll", path, sizeof(path)));
    TEST_ASSERT_TRUE(ZrParser_Writer_WriteAotLlvmFile(gState, &gFunction, path));
    text = ZrTests_ReadTextFile(path, &length);
    TEST_ASSERT_NOT_NULL(text);
    gWrittenPolls = 0u;
    for (const char *at = text; (at = strstr(at, "call void @ZrLibrary_AotRuntime_SafePoint(")) != NULL; at++) gWrittenPolls++;
    /* Only exported functions can be looked up in an image. */
    internal = strstr(text, "define internal i64 @zr_aot_fn_0(");
    TEST_ASSERT_NOT_NULL(internal);
    memset(internal + strlen("define "), ' ', strlen("internal"));

    TEST_ASSERT_TRUE(ZrCore_MachineTarget_Host(&host));
    TEST_ASSERT_EQUAL_INT_MESSAGE(ZR_MACHINE_OK, ZrCore_MachineIr_ParseText(text, length, &module, &diagnostic),
                                  diagnostic.message);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ZR_MACHINE_OK, ZrCore_MachineCode_Compile(&module, &host, &object, &diagnostic),
                                  diagnostic.message);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ZR_MACHINE_OK,
                                  ZrCore_MachineExecutable_Load(&object, resolve, ZR_NULL, &image, &diagnostic),
                                  diagnostic.message);
    *native = (FNative)ZrCore_MachineExecutable_Find(image, "zr_aot_fn_0");
    TEST_ASSERT_TRUE(*native != NULL);
    ZrCore_MachineObject_Free(&object);
    ZrCore_MachineIr_Free(&module);
    free(text);
    gFunction.instructionsList = ZR_NULL;
    gFunction.instructionsLength = 0u;
    gFunction.constantValueList = ZR_NULL;
    gFunction.constantValueLength = 0u;
    return image;
}

static void fill(const SZrTypeValue *left, const SZrTypeValue *right) {
    for (TZrUInt32 index = 0u; index < SLOTS; index++) {
        ZrCore_Value_InitAsUInt(gState, slot(index), 0xA5A5A5A500000000u + index);
    }
    if (left != ZR_NULL) *slot(LEFT) = *left;
    if (right != ZR_NULL) *slot(RIGHT) = *right;
}

static TZrBool same(const SZrTypeValue *a, const SZrTypeValue *b) {
    TZrBool payload = a->type == ZR_VALUE_TYPE_BOOL
                              ? (TZrBool)(a->value.nativeObject.nativeBool == b->value.nativeObject.nativeBool)
                              : (TZrBool)(a->value.nativeObject.nativeUInt64 == b->value.nativeObject.nativeUInt64);
    return (TZrBool)(payload && a->type == b->type && a->isGarbageCollectable == b->isGarbageCollectable &&
                     a->isNative == b->isNative && a->ownershipKind == b->ownershipKind &&
                     a->ownershipControl == b->ownershipControl && a->ownershipWeakRef == b->ownershipWeakRef);
}

/* The slots after the last run, which puts the old ones back. */
static SZrTypeValue gAfter[SLOTS];

/* True when the direct path did the work.  A full step must find every slot untouched. */
static TZrBool run(FNative native, SZrTypeValue *result) {
    SZrTypeValue before[SLOTS];
    TZrInt64 returned;

    for (TZrUInt32 index = 0u; index < SLOTS; index++) before[index] = *slot(index);
    gStepped = ZR_FALSE;
    gFailed = ZR_FALSE;
    gReturnedSlot = 0u;
    gPolls = 0u;
    returned = native(gState);
    TEST_ASSERT_EQUAL_INT64(gStepped ? 0 : 1, returned);
    TEST_ASSERT_EQUAL(gStepped, gFailed);
    if (result != ZR_NULL) *result = *slot(DESTINATION);
    for (TZrUInt32 index = 0u; index < SLOTS; index++) {
        if (gStepped || (gWritable & (1u << index)) == 0u) TEST_ASSERT_TRUE(same(&before[index], slot(index)));
        gAfter[index] = *slot(index);
        *slot(index) = before[index];
    }
    return (TZrBool)!gStepped;
}

static TZrUInt32 make_operands(SZrTypeValue *values) {
    static const TZrInt64 INTEGERS[] = {0,         1,         -1,        7,         -13,           INT32_MAX,
                                        INT32_MIN, 2147483648, INT64_MAX, INT64_MIN, INT64_MAX - 6, INT64_MIN + 6};
    static const TZrFloat64 FLOATS[] = {0.0, -0.0, 1.5, -2.25, 1e300, -1e300};
    TZrUInt32 count = 0u;

    for (size_t i = 0u; i < sizeof(INTEGERS) / sizeof(INTEGERS[0]); i++) {
        ZrCore_Value_InitAsInt(gState, &values[count++], INTEGERS[i]);
    }
    for (size_t i = 0u; i < sizeof(FLOATS) / sizeof(FLOATS[0]); i++) {
        ZrCore_Value_InitAsFloat(gState, &values[count++], FLOATS[i]);
    }
    ZrCore_Value_InitAsFloat(gState, &values[count], 0.0);
    values[count++].value.nativeObject.nativeUInt64 = 0x7FF8000000000000u; /* not a number */
    ZrCore_Value_InitAsUInt(gState, &values[count++], 9u);
    ZrCore_Value_InitAsBool(gState, &values[count++], ZR_TRUE);
    ZrCore_Value_ResetAsNull(&values[count++]);
    ZrCore_Value_InitAsInt(gState, &values[count], 5);
    values[count++].type = ZR_VALUE_TYPE_INT32;
    return count;
}

static TZrBool in_32_bits(TZrInt64 value) {
    return (TZrBool)(value >= INT32_MIN && value <= INT32_MAX);
}

/* The direct path must be taken for exactly these operands. */
static TZrBool is_direct(const SZrTypeValue *left, const SZrTypeValue *right, EZrValueType type, EOverflow overflow) {
    TZrInt64 a = left->value.nativeObject.nativeInt64;
    TZrInt64 b = right->value.nativeObject.nativeInt64;
    TZrInt64 ignored;
    if (left->type != type || right->type != type) return ZR_FALSE;
    if (overflow == ADDS) return ZrCore_Integer_TryAdd(a, b, &ignored);
    if (overflow == SUBTRACTS) return ZrCore_Integer_TrySubtract(a, b, &ignored);
    if (overflow == MULTIPLIES) return (TZrBool)(in_32_bits(a) && in_32_bits(b));
    if (overflow == DIVIDES) return (TZrBool)(b > 0);
    return ZR_TRUE;
}

static TZrInstruction binary(EZrInstructionCode opcode, TZrUInt32 right) {
    TZrInstruction instruction = make(opcode, DESTINATION);
    instruction.instruction.operand.operand1[0] = LEFT;
    instruction.instruction.operand.operand1[1] = (TZrUInt16)right;
    return instruction;
}

#define HELPER(NAME) ZrLibrary_AotRuntime_##NAME
#define CASE(OPCODE, NAME, OVERFLOW) {#OPCODE, ZR_INSTRUCTION_ENUM(OPCODE), HELPER(NAME), OVERFLOW}

static void check_binary(const SBinaryCase *cases, size_t count, EZrValueType type) {
    SZrTypeValue values[32];
    TZrUInt32 valueCount = make_operands(values);

    for (size_t i = 0u; i < count; i++) {
        FNative native;
        SZrMachineExecutable *image = compile(binary(cases[i].opcode, RIGHT), NO_CONSTANT, &native);
        for (TZrUInt32 l = 0u; l < valueCount; l++) {
            for (TZrUInt32 r = 0u; r < valueCount; r++) {
                SZrTypeValue result;
                fill(&values[l], &values[r]);
                TEST_ASSERT_EQUAL_MESSAGE(is_direct(&values[l], &values[r], type, cases[i].overflow),
                                          run(native, &result), cases[i].name);
                if (gStepped) continue;
                TEST_ASSERT_TRUE(cases[i].helper(gState, &gFrame, DESTINATION, LEFT, RIGHT));
                TEST_ASSERT_TRUE_MESSAGE(same(slot(DESTINATION), &result), cases[i].name);
            }
        }
        ZrCore_MachineExecutable_Free(image);
    }
}

static void test_integer_operations(void) {
    static const SBinaryCase CASES[] = {
            CASE(ADD_INT, AddInt, ADDS), CASE(ADD_SIGNED, AddSigned, ADDS),
            CASE(ADD_SIGNED_PLAIN_DEST, AddSigned, ADDS), CASE(SUB_INT, SubInt, SUBTRACTS),
            CASE(SUB_SIGNED, SubSigned, SUBTRACTS), CASE(MUL_SIGNED, MulSigned, MULTIPLIES),
            CASE(DIV_SIGNED, DivSigned, DIVIDES), CASE(MOD_SIGNED, Mod, DIVIDES),
            CASE(BITWISE_AND, BitwiseAnd, ANY), CASE(BITWISE_OR, BitwiseOr, ANY),
            CASE(BITWISE_XOR, BitwiseXor, ANY), CASE(LOGICAL_EQUAL_SIGNED, LogicalEqualSigned, ANY),
            CASE(LOGICAL_NOT_EQUAL_SIGNED, LogicalNotEqualSigned, ANY),
            CASE(LOGICAL_LESS_SIGNED, LogicalLessSigned, ANY),
            CASE(LOGICAL_LESS_EQUAL_SIGNED, LogicalLessEqualSigned, ANY),
            CASE(LOGICAL_GREATER_SIGNED, LogicalGreaterSigned, ANY),
            CASE(LOGICAL_GREATER_EQUAL_SIGNED, LogicalGreaterEqualSigned, ANY)};
    check_binary(CASES, sizeof(CASES) / sizeof(CASES[0]), ZR_VALUE_TYPE_INT64);
}

static void test_float_operations(void) {
    static const SBinaryCase CASES[] = {
            CASE(ADD_FLOAT, AddFloat, ANY), CASE(SUB_FLOAT, SubFloat, ANY), CASE(MUL_FLOAT, MulFloat, ANY),
            CASE(DIV_FLOAT, DivFloat, ANY), CASE(LOGICAL_LESS_FLOAT, LogicalLessFloat, ANY),
            CASE(LOGICAL_LESS_EQUAL_FLOAT, LogicalLessEqualFloat, ANY),
            CASE(LOGICAL_GREATER_FLOAT, LogicalGreaterFloat, ANY),
            CASE(LOGICAL_GREATER_EQUAL_FLOAT, LogicalGreaterEqualFloat, ANY)};
    check_binary(CASES, sizeof(CASES) / sizeof(CASES[0]), ZR_VALUE_TYPE_DOUBLE);
}

static void check_constants(const SBinaryCase *cases, size_t count, EZrValueType type) {
    SZrTypeValue values[32];
    TZrUInt32 valueCount = make_operands(values);

    for (size_t i = 0u; i < count; i++) {
        TZrBool divides = (TZrBool)(strncmp(cases[i].name, "DIV", 3u) == 0 || strncmp(cases[i].name, "MOD", 3u) == 0);
        for (TZrUInt32 r = 0u; r < valueCount; r++) {
            TZrInt64 constant = values[r].value.nativeObject.nativeInt64;
            FNative native;
            SZrMachineExecutable *image;
            /* These constants have no direct path at all. */
            if (values[r].type != type || (divides && constant <= 0) ||
                (cases[i].overflow == MULTIPLIES && !in_32_bits(constant))) {
                continue;
            }
            image = compile(binary(cases[i].opcode, 0u), &values[r], &native);
            gFunction.constantValueList = &values[r];
            gFunction.constantValueLength = 1u;
            for (TZrUInt32 l = 0u; l < valueCount; l++) {
                SZrTypeValue result;
                fill(&values[l], ZR_NULL);
                TEST_ASSERT_EQUAL_MESSAGE(is_direct(&values[l], &values[r], type, cases[i].overflow),
                                          run(native, &result), cases[i].name);
                if (gStepped) continue;
                TEST_ASSERT_TRUE(cases[i].helper(gState, &gFrame, DESTINATION, LEFT, 0u));
                TEST_ASSERT_TRUE_MESSAGE(same(slot(DESTINATION), &result), cases[i].name);
            }
            gFunction.constantValueList = ZR_NULL;
            gFunction.constantValueLength = 0u;
            ZrCore_MachineExecutable_Free(image);
        }
    }
}

/* The full lowering of this comparison calls no helper. */
static TZrBool equals_constant(SZrState *state, ZrAotGeneratedFrame *frame, TZrUInt32 destination, TZrUInt32 left,
                               TZrUInt32 constantIndex) {
    ZrCore_Value_InitAsBool(state, slot(destination),
                            (TZrBool)(slot(left)->value.nativeObject.nativeInt64 ==
                                      frame->function->constantValueList[constantIndex].value.nativeObject.nativeInt64));
    return ZR_TRUE;
}

static void test_constant_operands(void) {
    static const SBinaryCase INTEGERS[] = {
            CASE(ADD_INT_CONST, AddIntConst, ADDS), CASE(ADD_SIGNED_CONST, AddSignedConst, ADDS),
            CASE(SUB_INT_CONST, SubIntConst, SUBTRACTS), CASE(SUB_SIGNED_CONST, SubSignedConst, SUBTRACTS),
            CASE(MUL_SIGNED_CONST, MulSignedConst, MULTIPLIES), CASE(DIV_SIGNED_CONST, DivSignedConst, ANY),
            CASE(MOD_SIGNED_CONST, ModSignedConst, ANY),
            {"LOGICAL_EQUAL_SIGNED_CONST", ZR_INSTRUCTION_ENUM(LOGICAL_EQUAL_SIGNED_CONST), equals_constant, ANY}};
    static const SBinaryCase FLOATS[] = {CASE(ADD_FLOAT_CONST, AddFloatConst, ANY),
                                         CASE(MUL_FLOAT_CONST, MulFloatConst, ANY)};
    check_constants(INTEGERS, sizeof(INTEGERS) / sizeof(INTEGERS[0]), ZR_VALUE_TYPE_INT64);
    check_constants(FLOATS, sizeof(FLOATS) / sizeof(FLOATS[0]), ZR_VALUE_TYPE_DOUBLE);
}

typedef struct {
    SBinaryCase operation;
    TZrBool copies;       /* the left operand goes to RIGHT first */
    TZrInt32 constantSlot; /* the constant goes there, or nowhere when negative */
} SFusedCase;

/* A fused instruction leaves the same slots behind as the plain instructions it replaces, or it writes nothing. */
static void test_fused_constant_operands(void) {
#define FUSED(OPCODE, NAME, OVERFLOW, COPIES, SLOT) {CASE(OPCODE, NAME, OVERFLOW), COPIES, SLOT}
    static const SFusedCase CASES[] = {
            FUSED(ADD_SIGNED_LOAD_CONST, AddSignedConst, ADDS, ZR_FALSE, RIGHT),
            FUSED(SUB_SIGNED_LOAD_CONST, SubSignedConst, SUBTRACTS, ZR_FALSE, RIGHT),
            FUSED(MUL_SIGNED_LOAD_CONST, MulSignedConst, MULTIPLIES, ZR_FALSE, RIGHT),
            FUSED(DIV_SIGNED_LOAD_CONST, DivSignedConst, DIVIDES, ZR_FALSE, RIGHT),
            FUSED(MOD_SIGNED_LOAD_CONST, ModSignedConst, DIVIDES, ZR_FALSE, RIGHT),
            FUSED(ADD_SIGNED_LOAD_STACK_CONST, AddSignedConst, ADDS, ZR_TRUE, -1),
            FUSED(SUB_SIGNED_LOAD_STACK_CONST, SubSignedConst, SUBTRACTS, ZR_TRUE, -1),
            FUSED(MUL_SIGNED_LOAD_STACK_CONST, MulSignedConst, MULTIPLIES, ZR_TRUE, -1),
            FUSED(DIV_SIGNED_LOAD_STACK_CONST, DivSignedConst, DIVIDES, ZR_TRUE, -1),
            FUSED(MOD_SIGNED_LOAD_STACK_CONST, ModSignedConst, DIVIDES, ZR_TRUE, -1),
            /* This slot shares its byte with the index of the constant. */
            FUSED(ADD_SIGNED_LOAD_STACK_LOAD_CONST, AddSignedConst, ADDS, ZR_TRUE, 0)};
#undef FUSED
    SZrTypeValue values[32];
    TZrUInt32 valueCount = make_operands(values);

    for (size_t i = 0u; i < sizeof(CASES) / sizeof(CASES[0]); i++) {
        const SBinaryCase *operation = &CASES[i].operation;
        gWritable = (1u << DESTINATION) | (1u << RIGHT) | (CASES[i].constantSlot >= 0 ? 1u << CASES[i].constantSlot : 0u);
        for (TZrUInt32 r = 0u; r < valueCount; r++) {
            TZrInstruction instruction = make(operation->opcode, DESTINATION);
            FNative native;
            SZrMachineExecutable *image;

            /* The second test leaves out constants without a direct path. */
            if (values[r].type != ZR_VALUE_TYPE_INT64 ||
                !is_direct(&values[1], &values[r], ZR_VALUE_TYPE_INT64,
                           operation->overflow == ADDS || operation->overflow == SUBTRACTS ? ANY : operation->overflow)) {
                continue;
            }
            instruction.instruction.operand.operand0[0] = LEFT;
            instruction.instruction.operand.operand0[1] = RIGHT;
            image = compile(instruction, &values[r], &native);
            gFunction.constantValueList = &values[r];
            gFunction.constantValueLength = 1u;
            for (TZrUInt32 l = 0u; l < valueCount; l++) {
                TZrBool direct = is_direct(&values[l], &values[r], ZR_VALUE_TYPE_INT64, operation->overflow);

                fill(&values[l], ZR_NULL);
                TEST_ASSERT_EQUAL_MESSAGE(direct, run(native, ZR_NULL), operation->name);
                if (!direct) continue;
                if (CASES[i].copies) TEST_ASSERT_TRUE_MESSAGE(same(&values[l], &gAfter[RIGHT]), operation->name);
                if (CASES[i].constantSlot >= 0) {
                    TEST_ASSERT_TRUE_MESSAGE(same(&values[r], &gAfter[CASES[i].constantSlot]), operation->name);
                }
                TEST_ASSERT_TRUE(operation->helper(gState, &gFrame, DESTINATION, LEFT, 0u));
                TEST_ASSERT_TRUE_MESSAGE(same(slot(DESTINATION), &gAfter[DESTINATION]), operation->name);
            }
            fill(&values[1], ZR_NULL);
            slot(RIGHT)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_SHARED;
            TEST_ASSERT_FALSE_MESSAGE(run(native, ZR_NULL), operation->name);
            gFunction.constantValueList = ZR_NULL;
            gFunction.constantValueLength = 0u;
            ZrCore_MachineExecutable_Free(image);
        }
    }
    gWritable = 1u << DESTINATION;
}

static void test_fused_slot_operands(void) {
    static const SBinaryCase CASES[] = {CASE(ADD_SIGNED_LOAD_STACK, AddSigned, ADDS),
                                        CASE(MUL_SIGNED_LOAD_STACK, MulSigned, MULTIPLIES),
                                        {"ADD_SIGNED_MOD_CONST", ZR_INSTRUCTION_ENUM(ADD_SIGNED_MOD_CONST), ZR_NULL, ADDS}};
    SZrTypeValue values[32];
    TZrUInt32 valueCount = make_operands(values);
    SZrTypeValue seven;

    ZrCore_Value_InitAsInt(gState, &seven, 7);
    for (size_t i = 0u; i < sizeof(CASES) / sizeof(CASES[0]); i++) {
        TZrInstruction instruction = make(CASES[i].opcode, DESTINATION);
        FNative native;
        SZrMachineExecutable *image;

        instruction.instruction.operand.operand0[0] = LEFT;
        instruction.instruction.operand.operand0[1] = RIGHT;
        image = compile(instruction, &seven, &native);
        gFunction.constantValueList = &seven;
        gFunction.constantValueLength = 1u;
        for (TZrUInt32 l = 0u; l < valueCount; l++) {
            for (TZrUInt32 r = 0u; r < valueCount; r++) {
                fill(&values[l], &values[r]);
                TEST_ASSERT_EQUAL_MESSAGE(is_direct(&values[l], &values[r], ZR_VALUE_TYPE_INT64, CASES[i].overflow),
                                          run(native, ZR_NULL), CASES[i].name);
                if (gStepped) continue;
                TEST_ASSERT_TRUE(CASES[i].helper != ZR_NULL
                                         ? CASES[i].helper(gState, &gFrame, DESTINATION, LEFT, RIGHT)
                                         : HELPER(AddSignedModConst)(gState, &gFrame, DESTINATION, LEFT, RIGHT, 0u));
                TEST_ASSERT_TRUE_MESSAGE(same(slot(DESTINATION), &gAfter[DESTINATION]), CASES[i].name);
            }
        }
        gFunction.constantValueList = ZR_NULL;
        gFunction.constantValueLength = 0u;
        ZrCore_MachineExecutable_Free(image);
    }
}

/* Instructions without a direct path publish their position in place, just as the helper does. */
static void test_direct_step_publishes_the_position(void) {
    TZrInstruction code[3];
    TZrInstruction jump = make(ZR_INSTRUCTION_ENUM(JUMP), 0u);
    SZrCallInfo *callInfo = gFrame.callInfo;
    FNative native;
    SZrMachineExecutable *image;

    jump.instruction.operand.operand2[0] = 1;
    image = compile(jump, NO_CONSTANT, &native);
    memset(code, 0, sizeof(code));
    gFunction.instructionsList = code;
    gFunction.instructionsLength = 3u;
    for (int observed = 0; observed <= 1; observed++) {
        fill(ZR_NULL, ZR_NULL);
        callInfo->context.context.programCounter = ZR_NULL;
        gFrame.lastObservedInstructionIndex = UINT32_MAX;
        gFrame.observationMask = observed ? UINT32_MAX : 0u;
        gFrame.slotBase = ZR_NULL;
        gState->callInfoList = ZR_NULL;
        gState->stackTop.valuePointer = callInfo->functionBase.valuePointer;
        TEST_ASSERT_TRUE(run(native, ZR_NULL));
        TEST_ASSERT_EQUAL_UINT32(TAKEN, gReturnedSlot);
        TEST_ASSERT_EQUAL_PTR(callInfo, gState->callInfoList);
        TEST_ASSERT_EQUAL_PTR(callInfo->functionTop.valuePointer, gState->stackTop.valuePointer);
        TEST_ASSERT_EQUAL_PTR(callInfo->functionBase.valuePointer + 1, gReturnFrame.slotBase);
        TEST_ASSERT_EQUAL_UINT32(2u, gReturnFrame.currentInstructionIndex);
        TEST_ASSERT_EQUAL_UINT32(observed ? 2u : UINT32_MAX, gReturnFrame.lastObservedInstructionIndex);
        TEST_ASSERT_EQUAL_PTR(observed ? &code[2] : ZR_NULL, callInfo->context.context.programCounter);
    }
    gFrame.slotBase = callInfo->functionBase.valuePointer + 1;
    gFrame.observationMask = 0u;
    gFunction.instructionsList = ZR_NULL;
    gFunction.instructionsLength = 0u;
    ZrCore_MachineExecutable_Free(image);
}

static void test_branches(void) {
    static const SBranchCase CASES[] = {
            {"greater", ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED), HELPER(ShouldJumpIfGreaterSigned), ZR_FALSE},
            {"less or equal", ZR_INSTRUCTION_ENUM(JUMP_IF_LESS_EQUAL_SIGNED), HELPER(ShouldJumpIfLessEqualSigned),
             ZR_FALSE},
            {"not equal", ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED), HELPER(ShouldJumpIfNotEqualSigned),
             ZR_FALSE},
            {"greater or equal constant", ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_EQUAL_SIGNED_CONST),
             HELPER(ShouldJumpIfGreaterEqualSignedConst), ZR_TRUE},
            {"greater constant", ZR_INSTRUCTION_ENUM(JUMP_IF_GREATER_SIGNED_CONST),
             HELPER(ShouldJumpIfGreaterSignedConst), ZR_TRUE},
            {"not equal constant", ZR_INSTRUCTION_ENUM(JUMP_IF_NOT_EQUAL_SIGNED_CONST),
             HELPER(ShouldJumpIfNotEqualSignedConst), ZR_TRUE}};
    SZrTypeValue values[32];
    TZrUInt32 valueCount = make_operands(values);

    for (size_t i = 0u; i < sizeof(CASES) / sizeof(CASES[0]); i++) {
        for (TZrUInt32 r = 0u; r < valueCount; r++) {
            TZrInstruction instruction = make(CASES[i].opcode, LEFT);
            FNative native;
            SZrMachineExecutable *image;
            if (CASES[i].constant && values[r].type != ZR_VALUE_TYPE_INT64) continue;
            instruction.instruction.operand.operand1[0] = CASES[i].constant ? 0u : RIGHT;
            instruction.instruction.operand.operand1[1] = 1u; /* one past the next instruction */
            image = compile(instruction, &values[r], &native);
            gFunction.constantValueList = &values[r];
            gFunction.constantValueLength = 1u;
            for (TZrUInt32 l = 0u; l < valueCount; l++) {
                TZrBool taken = ZR_FALSE;
                fill(&values[l], &values[r]);
                TEST_ASSERT_EQUAL_MESSAGE(is_direct(&values[l], &values[r], ZR_VALUE_TYPE_INT64, ANY),
                                          run(native, ZR_NULL), CASES[i].name);
                if (gStepped) continue;
                TEST_ASSERT_TRUE(CASES[i].helper(gState, &gFrame, LEFT, CASES[i].constant ? 0u : RIGHT, &taken));
                TEST_ASSERT_EQUAL_UINT32_MESSAGE(taken ? TAKEN : NOT_TAKEN, gReturnedSlot, CASES[i].name);
            }
            gFunction.constantValueList = ZR_NULL;
            gFunction.constantValueLength = 0u;
            ZrCore_MachineExecutable_Free(image);
        }
    }
}

static void test_jumps(void) {
    TZrInstruction instruction = make(ZR_INSTRUCTION_ENUM(JUMP_IF), LEFT);
    SZrTypeValue value;
    FNative native;
    SZrMachineExecutable *image;

    instruction.instruction.operand.operand2[0] = 1;
    image = compile(instruction, NO_CONSTANT, &native);
    for (int truth = 0; truth < 2; truth++) {
        ZrCore_Value_InitAsBool(gState, &value, (TZrBool)truth);
        fill(&value, ZR_NULL);
        TEST_ASSERT_TRUE(run(native, ZR_NULL));
        TEST_ASSERT_EQUAL_UINT32(truth ? NOT_TAKEN : TAKEN, gReturnedSlot);
    }
    ZrCore_Value_InitAsInt(gState, &value, 1);
    fill(&value, ZR_NULL);
    TEST_ASSERT_FALSE(run(native, ZR_NULL));
    ZrCore_MachineExecutable_Free(image);

    instruction = make(ZR_INSTRUCTION_ENUM(JUMP), 0u);
    instruction.instruction.operand.operand2[0] = 1;
    image = compile(instruction, NO_CONSTANT, &native);
    fill(ZR_NULL, ZR_NULL);
    TEST_ASSERT_TRUE(run(native, ZR_NULL));
    TEST_ASSERT_EQUAL_UINT32(TAKEN, gReturnedSlot);
    ZrCore_MachineExecutable_Free(image);
}

/* A loop polls every few passes, and a function that calls polls on entry.  Other code never does. */
/* Loops alone do not poll often enough when each pass allocates. */
static void test_allocations_poll(void) {
    static const EZrInstructionCode ALLOCATES[] = {
            ZR_INSTRUCTION_ENUM(TO_STRING),    ZR_INSTRUCTION_ENUM(ADD_STRING),   ZR_INSTRUCTION_ENUM(CREATE_OBJECT),
            ZR_INSTRUCTION_ENUM(CREATE_ARRAY)};
    FNative native;

    for (size_t i = 0u; i < sizeof(ALLOCATES) / sizeof(ALLOCATES[0]); i++) {
        ZrCore_MachineExecutable_Free(compile(binary(ALLOCATES[i], RIGHT), NO_CONSTANT, &native));
        TEST_ASSERT_EQUAL_UINT32(1u, gWrittenPolls);
    }
    ZrCore_MachineExecutable_Free(compile(binary(ZR_INSTRUCTION_ENUM(ADD_SIGNED), RIGHT), NO_CONSTANT, &native));
    TEST_ASSERT_EQUAL_UINT32(0u, gWrittenPolls);
}

static void test_loops_poll(void) {
    TZrInstruction instruction = make(ZR_INSTRUCTION_ENUM(JUMP_IF), DESTINATION);
    FNative native;
    SZrMachineExecutable *image;

    /* Jumps to itself until the slot is true, and only a poll sets it. */
    instruction.instruction.operand.operand2[0] = -1;
    image = compile(instruction, NO_CONSTANT, &native);
    fill(ZR_NULL, ZR_NULL);
    ZrCore_Value_InitAsBool(gState, slot(DESTINATION), ZR_FALSE);
    gLastPoll = 3u;
    TEST_ASSERT_TRUE(run(native, ZR_NULL));
    gLastPoll = 0u;
    TEST_ASSERT_EQUAL_UINT32(3u, gPolls);
    TEST_ASSERT_EQUAL_UINT32(NOT_TAKEN, gReturnedSlot);
    ZrCore_MachineExecutable_Free(image);

    image = compile(make(ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL), DESTINATION), NO_CONSTANT, &native);
    gFrame.stepSignal = &gEveryInstruction;
    TEST_ASSERT_FALSE(run(native, ZR_NULL));
    gFrame.stepSignal = &gState->debugHookSignal;
    TEST_ASSERT_EQUAL_UINT32(1u, gPolls);
    ZrCore_MachineExecutable_Free(image);

    instruction = make(ZR_INSTRUCTION_ENUM(JUMP), 0u);
    instruction.instruction.operand.operand2[0] = 1;
    image = compile(instruction, NO_CONSTANT, &native);
    TEST_ASSERT_TRUE(run(native, ZR_NULL));
    TEST_ASSERT_EQUAL_UINT32(0u, gPolls);
    ZrCore_MachineExecutable_Free(image);
}

/* Owned values and struct objects need the runtime; everything else is a plain copy. */
static void test_copies_and_constants(void) {
    static const EZrInstructionCode COPIES[] = {ZR_INSTRUCTION_ENUM(GET_STACK), ZR_INSTRUCTION_ENUM(SET_STACK)};
    SZrTypeValue values[32];
    TZrUInt32 valueCount = make_operands(values);
    SZrString *string = ZrCore_String_Create(gState, "text", 4u);
    SZrObject *plain = ZrCore_Object_New(gState, ZR_NULL);
    SZrObject *structure = ZrCore_Object_NewCustomized(gState, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_STRUCT);
    SZrTypeValue result;
    SZrTypeValue heap;
    FNative native;
    SZrMachineExecutable *image;

    TEST_ASSERT_NOT_NULL(string);
    TEST_ASSERT_NOT_NULL(plain);
    TEST_ASSERT_NOT_NULL(structure);
    ZrCore_Value_InitAsRawObject(gState, &heap, ZR_CAST_RAW_OBJECT_AS_SUPER(string));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, heap.type);
    for (size_t i = 0u; i < 2u; i++) {
        TZrInstruction instruction = make(COPIES[i], DESTINATION);
        SZrTypeValue odd = heap;
        instruction.instruction.operand.operand2[0] = (TZrInt32)LEFT;
        image = compile(instruction, NO_CONSTANT, &native);
        for (TZrUInt32 v = 0u; v < valueCount; v++) {
            fill(&values[v], ZR_NULL);
            TEST_ASSERT_TRUE(run(native, &result));
            TEST_ASSERT_TRUE(same(&values[v], &result));
        }
        fill(&heap, ZR_NULL);
        TEST_ASSERT_TRUE(run(native, &result));
        TEST_ASSERT_TRUE(same(&heap, &result));

        ZrCore_Value_InitAsRawObject(gState, &odd, ZR_CAST_RAW_OBJECT_AS_SUPER(plain));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, odd.type);
        fill(&odd, ZR_NULL);
        TEST_ASSERT_TRUE(run(native, &result));
        TEST_ASSERT_TRUE(same(&odd, &result));
        ZrCore_Value_InitAsRawObject(gState, &odd, ZR_CAST_RAW_OBJECT_AS_SUPER(structure));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, odd.type);
        fill(&odd, ZR_NULL);
        TEST_ASSERT_FALSE(run(native, ZR_NULL));
        odd.value.object = ZR_NULL;
        fill(&odd, ZR_NULL);
        TEST_ASSERT_FALSE(run(native, ZR_NULL));
        odd = heap;
        odd.ownershipKind = ZR_OWNERSHIP_VALUE_KIND_SHARED;
        fill(&odd, ZR_NULL);
        TEST_ASSERT_FALSE(run(native, ZR_NULL));
        fill(&values[0], ZR_NULL);
        slot(DESTINATION)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_SHARED;
        TEST_ASSERT_FALSE(run(native, ZR_NULL));
        ZrCore_MachineExecutable_Free(image);
    }
    for (TZrUInt32 v = 0u; v < valueCount; v++) {
        TZrInstruction instruction = make(ZR_INSTRUCTION_ENUM(GET_CONSTANT), DESTINATION);
        image = compile(instruction, &values[v], &native);
        fill(ZR_NULL, ZR_NULL);
        TEST_ASSERT_TRUE(run(native, &result));
        TEST_ASSERT_TRUE(same(&values[v], &result));
        slot(DESTINATION)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_WEAK;
        TEST_ASSERT_FALSE(run(native, ZR_NULL));
        ZrCore_MachineExecutable_Free(image);
    }
    /* A string constant may move, so the code reads it from the function each time. */
    image = compile(make(ZR_INSTRUCTION_ENUM(GET_CONSTANT), DESTINATION), &heap, &native);
    gFunction.constantValueList = &heap;
    gFunction.constantValueLength = 1u;
    fill(ZR_NULL, ZR_NULL);
    TEST_ASSERT_TRUE(run(native, &result));
    TEST_ASSERT_TRUE(same(&heap, &result));
    ZrCore_Value_InitAsRawObject(gState, &heap, ZR_CAST_RAW_OBJECT_AS_SUPER(ZrCore_String_Create(gState, "moved", 5u)));
    TEST_ASSERT_TRUE(run(native, &result));
    TEST_ASSERT_TRUE(same(&heap, &result));
    gFunction.constantValueList = ZR_NULL;
    gFunction.constantValueLength = 0u;
    ZrCore_MachineExecutable_Free(image);

    image = compile(make(ZR_INSTRUCTION_ENUM(RESET_STACK_NULL), DESTINATION), NO_CONSTANT, &native);
    fill(ZR_NULL, ZR_NULL);
    TEST_ASSERT_TRUE(run(native, &result));
    ZrCore_Value_ResetAsNull(&heap);
    TEST_ASSERT_TRUE(same(&heap, &result));
    ZrCore_MachineExecutable_Free(image);
}

static void test_two_slots_are_reset_together(void) {
    TZrInstruction instruction = make(ZR_INSTRUCTION_ENUM(RESET_STACK_NULL2), DESTINATION);
    SZrTypeValue nothing;
    FNative native;
    SZrMachineExecutable *image;

    ZrCore_Value_ResetAsNull(&nothing);
    instruction.instruction.operand.operand1[0] = LEFT;
    image = compile(instruction, NO_CONSTANT, &native);
    gWritable |= 1u << LEFT;
    fill(ZR_NULL, ZR_NULL);
    TEST_ASSERT_TRUE(run(native, ZR_NULL));
    TEST_ASSERT_TRUE(same(&nothing, &gAfter[DESTINATION]));
    TEST_ASSERT_TRUE(same(&nothing, &gAfter[LEFT]));
    /* An owner in either slot leaves both to the full step. */
    slot(LEFT)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_SHARED;
    TEST_ASSERT_FALSE(run(native, ZR_NULL));
    fill(ZR_NULL, ZR_NULL);
    slot(DESTINATION)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_UNIQUE;
    TEST_ASSERT_FALSE(run(native, ZR_NULL));
    fill(ZR_NULL, ZR_NULL);
    gWritable &= ~(1u << LEFT);
    ZrCore_MachineExecutable_Free(image);
}

/* The receiver and the argument of a method call are copied in place, one by one, unless a copy needs the runtime. */
static void test_method_call_copies_its_operands(void) {
    SZrObject *plain = ZrCore_Object_New(gState, ZR_NULL);
    SZrObject *structure = ZrCore_Object_NewCustomized(gState, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_STRUCT);
    SZrTypeValue object, number, clone, owned;

    TEST_ASSERT_NOT_NULL(plain);
    TEST_ASSERT_NOT_NULL(structure);
    ZrCore_Value_InitAsRawObject(gState, &object, ZR_CAST_RAW_OBJECT_AS_SUPER(plain));
    ZrCore_Value_InitAsRawObject(gState, &clone, ZR_CAST_RAW_OBJECT_AS_SUPER(structure));
    ZrCore_Value_InitAsInt(gState, &number, 7);
    owned = object;
    owned.ownershipKind = ZR_OWNERSHIP_VALUE_KIND_SHARED;
    for (TZrUInt32 withArgument = 0u; withArgument < 2u; withArgument++) {
        TZrInstruction call = make(withArgument ? ZR_INSTRUCTION_ENUM(KNOWN_VM_MEMBER_CALL_LOAD1_U8)
                                                : ZR_INSTRUCTION_ENUM(KNOWN_NATIVE_MEMBER_CALL_RECV_U8),
                                   DESTINATION);
        FNative native;
        SZrMachineExecutable *image;
        const struct {
            const SZrTypeValue *receiver;
            const SZrTypeValue *argument;
            TZrUInt32 runtimeCopies[2]; /* without and with the argument */
        } cases[] = {{&object, &number, {0u, 0u}}, {&clone, &number, {LEFT, LEFT}},
                     {&object, &owned, {0u, RIGHT}}, {&owned, &clone, {LEFT, LEFT * 10u + RIGHT}}};

        call.instruction.operand.operand0[1] = LEFT;
        call.instruction.operand.operand0[2] = withArgument ? RIGHT : 0u;
        image = compile(call, NO_CONSTANT, &native);
        for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
            TZrUInt32 copies = cases[i].runtimeCopies[withArgument];

            fill(cases[i].receiver, cases[i].argument);
            gRuntimeCopies = 0u;
            gStepped = ZR_FALSE;
            gFailed = ZR_FALSE;
            TEST_ASSERT_EQUAL_INT64(0, native(gState));
            TEST_ASSERT_TRUE(gFailed);
            TEST_ASSERT_FALSE(gStepped);
            TEST_ASSERT_EQUAL_UINT32(copies, gRuntimeCopies);
            TEST_ASSERT_TRUE(same(cases[i].receiver, slot(LEFT)));
            TEST_ASSERT_TRUE(same(cases[i].argument, slot(RIGHT)));
            TEST_ASSERT_EQUAL((TZrBool)(copies != LEFT && copies < 10u),
                              same(cases[i].receiver, slot(DESTINATION + LEFT)));
            TEST_ASSERT_EQUAL((TZrBool)(withArgument && copies != RIGHT && copies < 10u),
                              same(cases[i].argument, slot(DESTINATION + RIGHT)));
        }
        /* An owner that the destination still holds is released by the runtime. */
        fill(&object, &number);
        slot(DESTINATION + LEFT)->ownershipKind = ZR_OWNERSHIP_VALUE_KIND_SHARED;
        gRuntimeCopies = 0u;
        TEST_ASSERT_EQUAL_INT64(0, native(gState));
        TEST_ASSERT_EQUAL_UINT32(LEFT, gRuntimeCopies);
        fill(ZR_NULL, ZR_NULL);
        ZrCore_MachineExecutable_Free(image);
    }
}

/* A debugger that wants lines must see every instruction, starting with the next one. */
static void test_line_signal_forces_the_full_step(void) {
    static const EZrInstructionCode OPCODES[] = {
            ZR_INSTRUCTION_ENUM(ADD_SIGNED), ZR_INSTRUCTION_ENUM(LOGICAL_LESS_SIGNED),
            ZR_INSTRUCTION_ENUM(BITWISE_AND)};
    volatile TZrDebugSignal signal = 0;
    SZrTypeValue one;
    FNative native;
    SZrMachineExecutable *image;
    TZrInstruction jump = make(ZR_INSTRUCTION_ENUM(JUMP), 0u);

    ZrCore_Value_InitAsInt(gState, &one, 1);
    gFrame.stepSignal = &signal;
    jump.instruction.operand.operand2[0] = 1;
    for (size_t i = 0u; i <= sizeof(OPCODES) / sizeof(OPCODES[0]); i++) {
        image = compile(i == 0u ? jump : binary(OPCODES[i - 1u], RIGHT), NO_CONSTANT, &native);
        fill(&one, &one);
        TEST_ASSERT_TRUE(run(native, ZR_NULL));
        signal = ZR_DEBUG_HOOK_MASK_LINE;
        TEST_ASSERT_FALSE(run(native, ZR_NULL));
        signal = (TZrDebugSignal)~ZR_DEBUG_HOOK_MASK_LINE;
        TEST_ASSERT_TRUE(run(native, ZR_NULL));
        signal = 0;
        ZrCore_MachineExecutable_Free(image);
    }
    gFrame.stepSignal = &gState->debugHookSignal;
}

int main(void) {
    SZrMachineTarget host;
    TZrStackValuePointer base;

    UNITY_BEGIN();
    if (!ZrCore_MachineTarget_Host(&host)) return UNITY_END();
    gState = ZrTests_Runtime_State_Create(ZR_NULL);
    if (gState == ZR_NULL || !ZrCore_Stack_GrowTo(gState, 128u, ZR_TRUE)) return 1;
    base = gState->stackBase.valuePointer + 8u;
    gState->baseCallInfo.functionBase.valuePointer = base - 1u;
    gState->baseCallInfo.functionTop.valuePointer = base + SLOTS;
    gState->baseCallInfo.metadataFunction = &gFunction;
    gState->callInfoList = &gState->baseCallInfo;
    gState->stackTop.valuePointer = base + SLOTS;
    ZrCore_RawObject_Construct(ZR_CAST_RAW_OBJECT_AS_SUPER(&gFunction), ZR_RAW_OBJECT_TYPE_FUNCTION);
    gFunction.stackSize = SLOTS;
    gFrame.function = &gFunction;
    gFrame.callInfo = &gState->baseCallInfo;
    gFrame.slotBase = base;
    gFrame.generatedFrameSlotCount = SLOTS;
    gFrame.stepSignal = &gState->debugHookSignal;
    RUN_TEST(test_integer_operations);
    RUN_TEST(test_float_operations);
    RUN_TEST(test_constant_operands);
    RUN_TEST(test_fused_constant_operands);
    RUN_TEST(test_fused_slot_operands);
    RUN_TEST(test_direct_step_publishes_the_position);
    RUN_TEST(test_branches);
    RUN_TEST(test_jumps);
    RUN_TEST(test_loops_poll);
    RUN_TEST(test_allocations_poll);
    RUN_TEST(test_copies_and_constants);
    RUN_TEST(test_two_slots_are_reset_together);
    RUN_TEST(test_method_call_copies_its_operands);
    RUN_TEST(test_line_signal_forces_the_full_step);
    ZrTests_Runtime_State_Destroy(gState);
    return UNITY_END();
}
