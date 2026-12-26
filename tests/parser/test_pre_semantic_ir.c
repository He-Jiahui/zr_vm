#include "unity.h"

#include <string.h>

#include "harness/runtime_support.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser/cfg.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/exec_ir_builder.h"
#include "zr_vm_parser/parser.h"
#include "zr_vm_parser/semantic_facts.h"
#include "zr_vm_parser/semantic_ir.h"
#define emit_instruction compiler_internal_emit_instruction
#include "compiler/compiler_internal.h"
#undef emit_instruction

ZR_PARSER_API void ZrParser_Compiler_PredeclareFunctionBindings(
        SZrCompilerState *cs, SZrAstNodeArray *statements);

static SZrState *g_state;

void setUp(void) {
    g_state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(g_state);
}

void tearDown(void) {
    if (g_state != ZR_NULL) {
        ZrTests_Runtime_State_Destroy(g_state);
        g_state = ZR_NULL;
    }
}

static SZrFileRange empty_range(void) {
    SZrFileRange range;

    memset(&range, 0, sizeof(range));
    return range;
}

static SZrSemanticIrInstructionSpec instruction_spec(EZrSemanticIrOpcode opcode,
                                                     TZrPlaceId placeId,
                                                     TZrValueId valueId,
                                                     TZrValueId resultValueId,
                                                     TZrTypeId typeId) {
    SZrSemanticIrInstructionSpec spec;

    memset(&spec, 0, sizeof(spec));
    spec.opcode = opcode;
    spec.placeId = placeId;
    spec.valueId = valueId;
    spec.resultValueId = resultValueId;
    spec.typeId = typeId;
    spec.targetBlockId = ZR_PARSER_CFG_INVALID_BLOCK_ID;
    spec.sourceRange = empty_range();
    return spec;
}

static TZrSemanticInstructionId emit_instruction(
        SZrSemanticIrFunction *function,
        SZrSemanticIrInstructionSpec spec) {
    TZrSemanticInstructionId instructionId =
            ZrParser_SemanticIr_Emit(function, &spec);

    TEST_ASSERT_NOT_EQUAL(ZR_SEMANTIC_INSTRUCTION_ID_INVALID, instructionId);
    return instructionId;
}

static void test_pre_semantic_ir_opcode_golden_covers_supported_families(void) {
    static const EZrSemanticIrOpcode opcodes[] = {
        ZR_SEMANTIC_IR_CONSTANT,
        ZR_SEMANTIC_IR_CONVERT,
        ZR_SEMANTIC_IR_PLACE_BASE,
        ZR_SEMANTIC_IR_PLACE_PROJECT,
        ZR_SEMANTIC_IR_LOAD,
        ZR_SEMANTIC_IR_STORE,
        ZR_SEMANTIC_IR_INITIALIZE,
        ZR_SEMANTIC_IR_MOVE,
        ZR_SEMANTIC_IR_COPY,
        ZR_SEMANTIC_IR_DROP,
        ZR_SEMANTIC_IR_BORROW_SHARED,
        ZR_SEMANTIC_IR_BORROW_MUT,
        ZR_SEMANTIC_IR_REBORROW,
        ZR_SEMANTIC_IR_END_LOAN,
        ZR_SEMANTIC_IR_DEREFERENCE,
        ZR_SEMANTIC_IR_CALL_TYPED,
        ZR_SEMANTIC_IR_CALL_VIRTUAL,
        ZR_SEMANTIC_IR_CALL_DYNAMIC,
        ZR_SEMANTIC_IR_CALL_META,
        ZR_SEMANTIC_IR_BRANCH,
        ZR_SEMANTIC_IR_SWITCH,
        ZR_SEMANTIC_IR_RETURN,
        ZR_SEMANTIC_IR_THROW,
        ZR_SEMANTIC_IR_SCOPE_ENTER,
        ZR_SEMANTIC_IR_SCOPE_EXIT,
        ZR_SEMANTIC_IR_CLEANUP,
        ZR_SEMANTIC_IR_VALUE_CONSTRUCT,
        ZR_SEMANTIC_IR_AGGREGATE_CONSTRUCT,
        ZR_SEMANTIC_IR_FIELD_INITIALIZE,
        ZR_SEMANTIC_IR_UNION_CONSTRUCT,
        ZR_SEMANTIC_IR_GC_NEW,
        ZR_SEMANTIC_IR_OWN_CONSTRUCT,
        ZR_SEMANTIC_IR_PROPERTY_GET,
        ZR_SEMANTIC_IR_PROPERTY_SET,
        ZR_SEMANTIC_IR_PROPERTY_REF_GET,
        ZR_SEMANTIC_IR_DESTRUCTURE_EVALUATE,
        ZR_SEMANTIC_IR_SHAPE_VALIDATE,
        ZR_SEMANTIC_IR_DESTRUCTURE_PROJECT,
        ZR_SEMANTIC_IR_DESTRUCTURE_LEAF_ASSIGN,
        ZR_SEMANTIC_IR_DESTRUCTURE_LEAF_BIND,
        ZR_SEMANTIC_IR_DESTRUCTURE_REST,
        ZR_SEMANTIC_IR_ITER_INIT,
        ZR_SEMANTIC_IR_ITER_MOVE_NEXT,
        ZR_SEMANTIC_IR_ITER_CURRENT,
        ZR_SEMANTIC_IR_EXCEPTION_PAYLOAD,
        ZR_SEMANTIC_IR_TYPE_TEST,
        ZR_SEMANTIC_IR_ADD,
        ZR_SEMANTIC_IR_SUB,
        ZR_SEMANTIC_IR_MUL,
        ZR_SEMANTIC_IR_DIV,
    };
    static const char expected[] =
        "1 constant type=5 place=1 value=1 result=2\n"
        "2 convert type=5 place=1 value=1 result=2\n"
        "3 place.base type=5 place=1 value=1 result=2\n"
        "4 place.project type=5 place=1 value=1 result=2\n"
        "5 load type=5 place=1 value=1 result=2\n"
        "6 store type=5 place=1 value=1 result=2\n"
        "7 initialize type=5 place=1 value=1 result=2\n"
        "8 move type=5 place=1 value=1 result=2\n"
        "9 copy type=5 place=1 value=1 result=2\n"
        "10 drop type=5 place=1 value=1 result=2\n"
        "11 borrow.shared type=5 place=1 value=1 result=2\n"
        "12 borrow.mut type=5 place=1 value=1 result=2\n"
        "13 reborrow type=5 place=1 value=1 result=2\n"
        "14 loan.end type=5 place=1 value=1 result=2\n"
        "15 dereference type=5 place=1 value=1 result=2\n"
        "16 call.typed type=5 place=1 value=1 result=2\n"
        "17 call.virtual type=5 place=1 value=1 result=2\n"
        "18 call.dynamic type=5 place=1 value=1 result=2\n"
        "19 call.meta type=5 place=1 value=1 result=2\n"
        "20 branch type=5 place=1 value=1 result=2\n"
        "21 switch type=5 place=1 value=1 result=2\n"
        "22 return type=5 place=1 value=1 result=2\n"
        "23 throw type=5 place=1 value=1 result=2\n"
        "24 scope.enter type=5 place=1 value=1 result=2\n"
        "25 scope.exit type=5 place=1 value=1 result=2\n"
        "26 cleanup type=5 place=1 value=1 result=2\n"
        "27 value.construct type=5 place=1 value=1 result=2 constructor=100663362\n"
        "28 aggregate.construct type=5 place=1 value=1 result=2\n"
        "29 field.initialize type=5 place=1 value=1 result=2\n"
        "30 union.construct type=5 place=1 value=1 result=2\n"
        "31 gc.new type=5 place=1 value=1 result=2\n"
        "32 own.construct type=5 place=1 value=1 result=2\n"
        "33 property.get type=5 place=1 value=1 result=2\n"
        "34 property.set type=5 place=1 value=1 result=2\n"
        "35 property.ref_get type=5 place=1 value=1 result=2\n"
        "36 destructure.evaluate type=5 place=1 value=1 result=2\n"
        "37 shape.validate type=5 place=1 value=1 result=2\n"
        "38 destructure.project type=5 place=1 value=1 result=2\n"
        "39 destructure.leaf_assign type=5 place=1 value=1 result=2\n"
        "40 destructure.leaf_bind type=5 place=1 value=1 result=2\n"
        "41 destructure.rest type=5 place=1 value=1 result=2\n"
        "42 iter.init type=5 place=1 value=1 result=2\n"
        "43 iter.move_next type=5 place=1 value=1 result=2\n"
        "44 iter.current type=5 place=1 value=1 result=2\n"
        "45 exception.payload type=5 place=1 value=1 result=2\n"
        "46 type.test type=5 match_type=6 place=1 value=1 result=2\n"
        "47 add type=5 place=1 value=1 result=2\n"
        "48 sub type=5 place=1 value=1 result=2\n"
        "49 mul type=5 place=1 value=1 result=2\n"
        "50 div type=5 place=1 value=1 result=2\n";
    SZrSemanticIrFunction function;
    SZrSemanticIrInstruction instruction;
    SZrParserPlaceBase base;
    TZrPlaceId placeId;
    TZrValueId sourceValueId;
    TZrValueId resultValueId;
    char actual[8192];
    TZrSize index;

    ZrParser_SemanticIrFunction_Init(g_state, &function, 11U, 12U);
    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_LOCAL;
    base.identity = 101U;
    placeId = ZrParser_SemanticIr_AddLocal(
            &function, 101U, &base, 5U, empty_range(), ZR_FALSE);
    TEST_ASSERT_NOT_EQUAL(ZR_PLACE_ID_INVALID, placeId);
    sourceValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    resultValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    TEST_ASSERT_NOT_EQUAL(ZR_VALUE_ID_INVALID, sourceValueId);
    TEST_ASSERT_NOT_EQUAL(ZR_VALUE_ID_INVALID, resultValueId);

    for (index = 0; index < ZR_ARRAY_COUNT(opcodes); index++) {
        memset(&instruction, 0, sizeof(instruction));
        instruction.id = (TZrSemanticInstructionId)(index + 1u);
        instruction.opcode = opcodes[index];
        instruction.placeId = placeId;
        instruction.valueId = sourceValueId;
        instruction.resultValueId = resultValueId;
        instruction.typeId = 5u;
        if (opcodes[index] == ZR_SEMANTIC_IR_VALUE_CONSTRUCT) {
            instruction.constructorId = 0x06000042U;
        }
        if (opcodes[index] == ZR_SEMANTIC_IR_TYPE_TEST) {
            instruction.matchTypeId = 6U;
        }
        ZrCore_Array_Push(g_state, &function.instructions, &instruction);
    }

    TEST_ASSERT_TRUE(ZrParser_SemanticIr_FormatGolden(
            &function, actual, sizeof(actual)));
    TEST_ASSERT_EQUAL_STRING(expected, actual);
    ZrParser_SemanticIrFunction_Free(g_state, &function);
}

static void test_value_construct_requires_destination_place_and_constructor_identity(void) {
    SZrSemanticIrFunction function;
    SZrParserPlaceBase base;
    SZrSemanticIrInstructionSpec spec;
    TZrPlaceId placeId;
    TZrValueId resultValueId;

    ZrParser_SemanticIrFunction_Init(g_state, &function, 31U, 32U);
    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_LOCAL;
    base.identity = 301U;
    placeId = ZrParser_SemanticIr_AddLocal(
            &function, 301U, &base, 5U, empty_range(), ZR_FALSE);
    resultValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());

    spec = instruction_spec(
            ZR_SEMANTIC_IR_VALUE_CONSTRUCT,
            placeId,
            ZR_VALUE_ID_INVALID,
            resultValueId,
            5U);
    spec.constructorId = 0x06000043U;
    emit_instruction(&function, spec);
    TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));
    TEST_ASSERT_EQUAL_UINT32(
            0x06000043U,
            ZrParser_SemanticIr_InstructionAt(&function, 0U)->constructorId);
    ZrParser_SemanticIrFunction_Free(g_state, &function);

    ZrParser_SemanticIrFunction_Init(g_state, &function, 31U, 32U);
    resultValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    spec = instruction_spec(
            ZR_SEMANTIC_IR_VALUE_CONSTRUCT,
            ZR_PLACE_ID_INVALID,
            ZR_VALUE_ID_INVALID,
            resultValueId,
            5U);
    spec.constructorId = 0x06000043U;
    emit_instruction(&function, spec);
    TEST_ASSERT_FALSE(ZrParser_SemanticIr_Validate(&function));
    ZrParser_SemanticIrFunction_Free(g_state, &function);

    ZrParser_SemanticIrFunction_Init(g_state, &function, 31U, 32U);
    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_LOCAL;
    base.identity = 301U;
    placeId = ZrParser_SemanticIr_AddLocal(
            &function, 301U, &base, 5U, empty_range(), ZR_FALSE);
    resultValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    spec = instruction_spec(
            ZR_SEMANTIC_IR_VALUE_CONSTRUCT,
            placeId,
            ZR_VALUE_ID_INVALID,
            resultValueId,
            5U);
    emit_instruction(&function, spec);
    TEST_ASSERT_FALSE(ZrParser_SemanticIr_Validate(&function));
    ZrParser_SemanticIrFunction_Free(g_state, &function);
}

static void test_type_test_requires_canonical_match_type_identity(void) {
    SZrSemanticIrFunction function;
    SZrSemanticIrInstructionSpec spec;
    TZrValueId sourceValueId;
    TZrValueId resultValueId;

    ZrParser_SemanticIrFunction_Init(g_state, &function, 33U, 34U);
    sourceValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    resultValueId = ZrParser_SemanticIr_AddValue(&function, 1U, empty_range());
    TEST_ASSERT_NOT_EQUAL(ZR_VALUE_ID_INVALID, sourceValueId);
    TEST_ASSERT_NOT_EQUAL(ZR_VALUE_ID_INVALID, resultValueId);

    spec = instruction_spec(
            ZR_SEMANTIC_IR_TYPE_TEST,
            ZR_PLACE_ID_INVALID,
            sourceValueId,
            resultValueId,
            1U);
    TEST_ASSERT_EQUAL_UINT32(
            ZR_SEMANTIC_INSTRUCTION_ID_INVALID,
            ZrParser_SemanticIr_Emit(&function, &spec));

    spec.matchTypeId = 6U;
    emit_instruction(&function, spec);
    TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));

    spec.opcode = ZR_SEMANTIC_IR_CONVERT;
    TEST_ASSERT_EQUAL_UINT32(
            ZR_SEMANTIC_INSTRUCTION_ID_INVALID,
            ZrParser_SemanticIr_Emit(&function, &spec));
    ZrParser_SemanticIrFunction_Free(g_state, &function);
}

static void test_semantic_result_has_one_definition(void) {
    SZrSemanticIrFunction function;
    SZrSemanticIrInstructionSpec spec;
    SZrSemanticIrValue *result;
    TZrValueId first;
    TZrValueId second;
    TZrValueId external;
    SZrSemanticIrValue *entry;

    ZrParser_SemanticIrFunction_Init(g_state, &function, 1u, 0u);
    first = ZrParser_SemanticIr_AddValue(&function, 1u, empty_range());
    TEST_ASSERT_NOT_EQUAL(ZR_VALUE_ID_INVALID, first);
    spec = instruction_spec(ZR_SEMANTIC_IR_CONSTANT, ZR_PLACE_ID_INVALID,
                            ZR_VALUE_ID_INVALID, first, 1u);
    TEST_ASSERT_EQUAL_UINT32(1u, ZrParser_SemanticIr_Emit(&function, &spec));
    TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));

    result = (SZrSemanticIrValue *)ZrCore_Array_Get(&function.values, first - 1u);
    TEST_ASSERT_NOT_NULL(result);
    result->definitionInstructionId = 0u;
    TEST_ASSERT_FALSE(ZrParser_SemanticIr_Validate(&function));
    result->definitionInstructionId = 1u;
    spec.opcode = ZR_SEMANTIC_IR_ADD;
    spec.valueId = first;
    spec.operands = &first;
    spec.operandCount = 1u;
    TEST_ASSERT_EQUAL_UINT32(ZR_SEMANTIC_INSTRUCTION_ID_INVALID,
                             ZrParser_SemanticIr_Emit(&function, &spec));
    TEST_ASSERT_EQUAL_UINT32(1u, function.instructions.length);
    TEST_ASSERT_EQUAL_UINT32(0u, function.valueOperands.length);
    TEST_ASSERT_EQUAL_UINT32(1u, function.sourceMap.length);
    TEST_ASSERT_EQUAL_UINT32(1u, result->definitionInstructionId);
    TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));

    second = ZrParser_SemanticIr_AddValue(&function, 1u, empty_range());
    TEST_ASSERT_NOT_EQUAL(ZR_VALUE_ID_INVALID, second);
    spec.resultValueId = second;
    TEST_ASSERT_EQUAL_UINT32(2u, ZrParser_SemanticIr_Emit(&function, &spec));
    TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));
    result = (SZrSemanticIrValue *)ZrCore_Array_Get(&function.values, first - 1u);
    result->definitionInstructionId = 2u;
    TEST_ASSERT_FALSE(ZrParser_SemanticIr_Validate(&function));
    result->definitionInstructionId = 1u;
    external = ZrParser_SemanticIr_AddValue(&function, 1u, empty_range());
    TEST_ASSERT_NOT_EQUAL(ZR_VALUE_ID_INVALID, external);
    entry = (SZrSemanticIrValue *)ZrCore_Array_Get(&function.values, external - 1u);
    TEST_ASSERT_NOT_NULL(entry);
    TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));
    entry->definitionInstructionId = 1u;
    TEST_ASSERT_FALSE(ZrParser_SemanticIr_Validate(&function));

    ZrParser_SemanticIrFunction_Free(g_state, &function);
}

static TZrBool semantic_ir_has_opcode(const SZrSemanticIrFunction *function,
                                      EZrSemanticIrOpcode opcode) {
    TZrSize index;

    if (function == ZR_NULL) {
        return ZR_FALSE;
    }
    for (index = 0; index < function->instructions.length; index++) {
        const SZrSemanticIrInstruction *instruction =
                ZrParser_SemanticIr_InstructionAt(function, index);
        if (instruction != ZR_NULL && instruction->opcode == opcode) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static void test_compiler_emits_validated_pre_semantic_ir_before_exec_sidecar(void) {
    static const EZrSemanticIrOpcode expectedOpcodes[] = {
        ZR_SEMANTIC_IR_CONSTANT,
        ZR_SEMANTIC_IR_PLACE_BASE,
        ZR_SEMANTIC_IR_PLACE_BASE,
        ZR_SEMANTIC_IR_PLACE_BASE,
        ZR_SEMANTIC_IR_INITIALIZE,
        ZR_SEMANTIC_IR_LOAD,
        ZR_SEMANTIC_IR_PLACE_BASE,
        ZR_SEMANTIC_IR_PLACE_BASE,
        ZR_SEMANTIC_IR_PLACE_BASE,
        ZR_SEMANTIC_IR_INITIALIZE,
        ZR_SEMANTIC_IR_LOAD,
        ZR_SEMANTIC_IR_PLACE_BASE,
        ZR_SEMANTIC_IR_STORE,
        ZR_SEMANTIC_IR_CONSTANT,
        ZR_SEMANTIC_IR_PLACE_BASE,
        ZR_SEMANTIC_IR_INITIALIZE,
        ZR_SEMANTIC_IR_PLACE_BASE,
        ZR_SEMANTIC_IR_INITIALIZE,
        ZR_SEMANTIC_IR_PLACE_BASE,
        ZR_SEMANTIC_IR_CONVERT,
        ZR_SEMANTIC_IR_INITIALIZE,
        ZR_SEMANTIC_IR_BRANCH,
        ZR_SEMANTIC_IR_RETURN,
    };
    static const TZrChar source[] =
            "var value: int = 1;\n"
            "var copy: int = value;\n"
            "value = copy;\n"
            "var label: string = \"text\";\n";
    SZrString *sourceName =
            ZrCore_String_Create(g_state, "pre_semantic_ir.zr", 18U);
    SZrAstNode *ast = ZrParser_Parse(
            g_state, source, sizeof(source) - 1U, sourceName);
    SZrCompilerState compiler;
    const SZrSemanticIrFunction *function;
    SZrFunction *compiledFunction;
    TZrSize index;

    TEST_ASSERT_NOT_NULL(ast);
    TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
    TEST_ASSERT_NOT_NULL(ast->data.script.statements);

    ZrParser_CompilerState_Init(&compiler, g_state);
    compiler.currentAst = ast;
    compiler.currentFunction = ZrCore_Function_New(g_state);
    TEST_ASSERT_NOT_NULL(compiler.currentFunction);

    for (index = 0; index < ast->data.script.statements->count; index++) {
        ZrParser_Statement_Compile(
                &compiler, ast->data.script.statements->nodes[index]);
    }

    TEST_ASSERT_FALSE(compiler.hasError);
    TEST_ASSERT_TRUE(ZrParser_Compiler_ValidatePreSemanticIr(&compiler));
    TEST_ASSERT_TRUE(ZrParser_Compiler_PreSemanticIrIsValidated(&compiler));
    TEST_ASSERT_TRUE(compiler.preSemanticIrCfgActive);
    function = ZrParser_Compiler_PreSemanticIr(&compiler);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_EQUAL_UINT64(
            ZR_ARRAY_COUNT(expectedOpcodes), function->instructions.length);
    for (index = 0; index < ZR_ARRAY_COUNT(expectedOpcodes); index++) {
        const SZrSemanticIrInstruction *instruction =
                ZrParser_SemanticIr_InstructionAt(function, index);
        TEST_ASSERT_NOT_NULL(instruction);
        TEST_ASSERT_EQUAL_INT(expectedOpcodes[index], instruction->opcode);
        if (instruction->opcode == ZR_SEMANTIC_IR_CONSTANT) {
            const SZrSemanticIrInstruction *temporaryBase =
                    ZrParser_SemanticIr_InstructionAt(function, index + 1U);
            const SZrSemanticIrValue *constantValue =
                    ZrParser_SemanticIr_Value(function, instruction->resultValueId);
            TEST_ASSERT_TRUE(instruction->hasConstantPoolIndex);
            TEST_ASSERT_TRUE(instruction->constantPoolIndex <
                             compiler.constants.length);
            if (index == 0U) {
                TEST_ASSERT_EQUAL_UINT32(0U, instruction->constantPoolIndex);
            }
            TEST_ASSERT_NOT_EQUAL(ZR_SEMANTIC_ID_INVALID, instruction->typeId);
            TEST_ASSERT_NOT_NULL(temporaryBase);
            TEST_ASSERT_NOT_NULL(constantValue);
            TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_IR_PLACE_BASE,
                                  temporaryBase->opcode);
            TEST_ASSERT_EQUAL_UINT32(instruction->typeId, constantValue->typeId);
            TEST_ASSERT_EQUAL_UINT32(instruction->typeId, temporaryBase->typeId);
            TEST_ASSERT_EQUAL_UINT32(instruction->id,
                                     constantValue->definitionInstructionId);
            if (index == 0U) {
                const SZrCanonicalTypeNode *type =
                        ZrParser_CanonicalType_Find(
                                compiler.semanticContext, instruction->typeId);
                TEST_ASSERT_NOT_NULL(type);
                TEST_ASSERT_EQUAL_INT(ZR_CANONICAL_TYPE_PRIMITIVE, type->kind);
                TEST_ASSERT_EQUAL_INT(
                        ZR_VALUE_TYPE_INT64, type->data.primitive.valueType);
            } else {
                const SZrSemanticIrInstruction *temporaryInit =
                        ZrParser_SemanticIr_InstructionAt(function, index + 2U);
                TZrSize typeIndex;
                const SZrTypeValue *poolValue =
                        (const SZrTypeValue *)ZrCore_Array_Get(
                                &compiler.constants,
                                instruction->constantPoolIndex);
                const SZrSemanticTypeRecord *typeRecord = ZR_NULL;
                TEST_ASSERT_NOT_NULL(temporaryInit);
                TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_IR_INITIALIZE,
                                      temporaryInit->opcode);
                TEST_ASSERT_EQUAL_UINT32(
                        instruction->typeId, temporaryInit->typeId);
                TEST_ASSERT_EQUAL_UINT32(
                        temporaryBase->placeId, temporaryInit->placeId);
                TEST_ASSERT_EQUAL_UINT32(
                        instruction->resultValueId, temporaryInit->valueId);
                TEST_ASSERT_NOT_NULL(poolValue);
                TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, poolValue->type);
                for (typeIndex = 0U;
                     typeIndex < compiler.semanticContext->types.length;
                     typeIndex++) {
                    const SZrSemanticTypeRecord *candidate =
                            (const SZrSemanticTypeRecord *)ZrCore_Array_Get(
                                    &compiler.semanticContext->types, typeIndex);
                    if (candidate != ZR_NULL &&
                        candidate->id == instruction->typeId) {
                        typeRecord = candidate;
                        break;
                    }
                }
                TEST_ASSERT_NOT_NULL(typeRecord);
                TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_TYPE_KIND_REFERENCE,
                                      typeRecord->kind);
                TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING,
                                      typeRecord->baseType);
            }
        }
        if (instruction->opcode == ZR_SEMANTIC_IR_LOAD) {
            const SZrSemanticIrInstruction *temporaryBase =
                    ZrParser_SemanticIr_InstructionAt(function, index + 1U);
            const SZrSemanticIrValue *loadedValue =
                    ZrParser_SemanticIr_Value(function, instruction->resultValueId);
            const SZrCanonicalTypeNode *type =
                    ZrParser_CanonicalType_Find(
                            compiler.semanticContext, instruction->typeId);
            TEST_ASSERT_NOT_NULL(temporaryBase);
            TEST_ASSERT_NOT_NULL(loadedValue);
            TEST_ASSERT_NOT_NULL(type);
            TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_IR_PLACE_BASE,
                                  temporaryBase->opcode);
            TEST_ASSERT_EQUAL_UINT32(instruction->id,
                                     loadedValue->definitionInstructionId);
            TEST_ASSERT_EQUAL_UINT32(instruction->typeId, loadedValue->typeId);
            TEST_ASSERT_EQUAL_UINT32(instruction->typeId, temporaryBase->typeId);
            TEST_ASSERT_EQUAL_INT(ZR_CANONICAL_TYPE_PRIMITIVE, type->kind);
            TEST_ASSERT_EQUAL_INT(
                    ZR_VALUE_TYPE_INT64, type->data.primitive.valueType);
        }
    }
    {
        const SZrSemanticIrInstruction *sourceLoad = ZR_NULL;
        const SZrSemanticIrInstruction *copyLoad = ZR_NULL;
        const SZrSemanticIrInstruction *assignmentStore = ZR_NULL;
        const SZrSemanticIrInstruction *localInitialize = ZR_NULL;
        const SZrSemanticIrInstruction *copyInitialize = ZR_NULL;
        const SZrSemanticIrInstruction *literalDefinition =
                ZrParser_SemanticIr_InstructionAt(function, 0U);
        const SZrSemanticIrInstruction *localDefinition;
        const SZrSemanticIrValue *assignedValue;

        for (index = 0U; index < function->instructions.length; index++) {
            const SZrSemanticIrInstruction *instruction =
                    ZrParser_SemanticIr_InstructionAt(function, index);
            if (instruction->opcode == ZR_SEMANTIC_IR_LOAD) {
                sourceLoad = instruction;
                if (copyLoad == ZR_NULL) {
                    copyLoad = instruction;
                }
            } else if (instruction->opcode == ZR_SEMANTIC_IR_STORE) {
                assignmentStore = instruction;
            } else if (instruction->opcode == ZR_SEMANTIC_IR_INITIALIZE &&
                       instruction->symbolId != ZR_SEMANTIC_ID_INVALID) {
                if (localInitialize == ZR_NULL) {
                    localInitialize = instruction;
                } else if (copyInitialize == ZR_NULL) {
                    copyInitialize = instruction;
                }
            }
        }
        TEST_ASSERT_NOT_NULL(literalDefinition);
        TEST_ASSERT_NOT_NULL(localInitialize);
        assignedValue = ZrParser_SemanticIr_Value(
                function, localInitialize->valueId);
        TEST_ASSERT_NOT_NULL(assignedValue);
        TEST_ASSERT_NOT_EQUAL(ZR_SEMANTIC_INSTRUCTION_ID_INVALID,
                              assignedValue->definitionInstructionId);
        localDefinition = ZrParser_SemanticIr_InstructionAt(
                function, assignedValue->definitionInstructionId - 1U);
        TEST_ASSERT_NOT_NULL(localDefinition);
        TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_IR_CONSTANT,
                              localDefinition->opcode);
        TEST_ASSERT_EQUAL_UINT32(literalDefinition->id, localDefinition->id);
        TEST_ASSERT_EQUAL_UINT32(literalDefinition->resultValueId,
                                 localInitialize->valueId);
        TEST_ASSERT_EQUAL_UINT32(literalDefinition->typeId,
                                 localInitialize->typeId);
        TEST_ASSERT_NOT_NULL(copyLoad);
        TEST_ASSERT_NOT_NULL(copyInitialize);
        TEST_ASSERT_EQUAL_UINT32(copyLoad->resultValueId,
                                 copyInitialize->valueId);
        TEST_ASSERT_EQUAL_UINT32(copyLoad->typeId, copyInitialize->typeId);
        TEST_ASSERT_NOT_NULL(sourceLoad);
        TEST_ASSERT_NOT_NULL(assignmentStore);
        TEST_ASSERT_NOT_EQUAL(ZR_VALUE_ID_INVALID, sourceLoad->resultValueId);
        TEST_ASSERT_EQUAL_UINT32(sourceLoad->resultValueId,
                                 assignmentStore->valueId);
        assignedValue = ZrParser_SemanticIr_Value(
                function, assignmentStore->valueId);
        TEST_ASSERT_NOT_NULL(assignedValue);
        TEST_ASSERT_EQUAL_UINT32(sourceLoad->id,
                                 assignedValue->definitionInstructionId);
    }
    TEST_ASSERT_TRUE(semantic_ir_has_opcode(
            function, ZR_SEMANTIC_IR_INITIALIZE));
    TEST_ASSERT_TRUE(semantic_ir_has_opcode(function, ZR_SEMANTIC_IR_LOAD));
    TEST_ASSERT_TRUE(semantic_ir_has_opcode(function, ZR_SEMANTIC_IR_STORE));
    TEST_ASSERT_NULL(compiler.currentFunction->semIrInstructions);
    TEST_ASSERT_EQUAL_UINT32(
            0U, compiler.currentFunction->semIrInstructionLength);

    ZrCore_Function_Free(g_state, compiler.currentFunction);
    compiler.currentFunction = ZR_NULL;
    ZrParser_CompilerState_Free(&compiler);

    compiledFunction = ZrParser_Compiler_Compile(g_state, ast);
    TEST_ASSERT_NOT_NULL(compiledFunction);
    ZrCore_Function_Free(g_state, compiledFunction);
    ZrParser_Ast_Free(g_state, ast);
}

static TZrUInt32 append_block(SZrParserCfg *cfg, EZrParserCfgBlockKind kind) {
    TZrUInt32 blockId = ZrParser_Cfg_AppendBlock(g_state, cfg, kind, ZR_NULL);

    TEST_ASSERT_NOT_EQUAL(ZR_PARSER_CFG_INVALID_BLOCK_ID, blockId);
    return blockId;
}

static void bind_block(SZrSemanticIrFunction *function,
                       SZrParserCfg *cfg,
                       TZrUInt32 blockId,
                       TZrUInt32 first,
                       TZrUInt32 count,
                       EZrParserCfgTerminatorKind terminatorKind) {
    TEST_ASSERT_TRUE(ZrParser_SemanticIr_BindBlockRange(
            function, cfg, blockId, first, count, terminatorKind));
}

static void test_field_initialization_tracks_partial_parent_and_cleanup_bitmap(void) {
    SZrSemanticIrFunction function;
    SZrSemanticFlowResult result;
    SZrParserPlaceBase base;
    SZrParserPlaceProjection projection;
    SZrSemanticIrInstructionSpec spec;
    const SZrSemanticBlockFlowFacts *facts;
    const SZrSemanticPlaceFlowState *flowState;
    TZrPlaceId parentPlace;
    TZrPlaceId fieldPlaces[2];
    TZrValueId fieldValue;
    TZrValueId constructedValue;
    TZrUInt64 initializedFields[1] = {0u};
    SZrParserCfg *cfg;
    TZrUInt32 entryBlock;
    TZrUInt32 commitBlock;
    TZrUInt32 exitBlock;

    ZrParser_SemanticIrFunction_Init(g_state, &function, 35U, 36U);
    ZrParser_SemanticFlowResult_Init(g_state, &result);
    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_LOCAL;
    base.identity = 350U;
    parentPlace = ZrParser_SemanticIr_AddLocal(
            &function, 350U, &base, 50U, empty_range(), ZR_FALSE);
    TEST_ASSERT_NOT_EQUAL(ZR_PLACE_ID_INVALID, parentPlace);

    memset(&projection, 0, sizeof(projection));
    projection.kind = ZR_PARSER_PLACE_PROJECTION_FIELD;
    projection.data.symbolId = 351U;
    fieldPlaces[0] = ZrParser_PlaceGraph_Project(
            &function.places, parentPlace, &projection, 51U, empty_range());
    projection.data.symbolId = 352U;
    fieldPlaces[1] = ZrParser_PlaceGraph_Project(
            &function.places, parentPlace, &projection, 52U, empty_range());
    TEST_ASSERT_NOT_EQUAL(ZR_PLACE_ID_INVALID, fieldPlaces[0]);
    TEST_ASSERT_NOT_EQUAL(ZR_PLACE_ID_INVALID, fieldPlaces[1]);

    fieldValue = ZrParser_SemanticIr_AddValue(&function, 51U, empty_range());
    spec = instruction_spec(
            ZR_SEMANTIC_IR_FIELD_INITIALIZE,
            fieldPlaces[0],
            fieldValue,
            ZR_VALUE_ID_INVALID,
            51U);
    emit_instruction(&function, spec);
    constructedValue = ZrParser_SemanticIr_AddValue(
            &function, 50U, empty_range());
    spec = instruction_spec(
            ZR_SEMANTIC_IR_VALUE_CONSTRUCT,
            parentPlace,
            ZR_VALUE_ID_INVALID,
            constructedValue,
            50U);
    spec.constructorId = 353U;
    emit_instruction(&function, spec);

    cfg = &function.cfg;
    entryBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_ENTRY);
    commitBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_STATEMENT);
    exitBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_EXIT);
    cfg->entryBlockId = entryBlock;
    cfg->exitBlockId = exitBlock;
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, entryBlock, commitBlock, ZR_PARSER_CFG_EDGE_NORMAL, ZR_NULL));
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, commitBlock, exitBlock, ZR_PARSER_CFG_EDGE_RETURN, ZR_NULL));
    bind_block(&function, cfg, entryBlock, 0U, 1U, ZR_PARSER_CFG_TERMINATOR_BRANCH);
    bind_block(&function, cfg, commitBlock, 1U, 1U, ZR_PARSER_CFG_TERMINATOR_RETURN);
    bind_block(&function, cfg, exitBlock, 2U, 0U, ZR_PARSER_CFG_TERMINATOR_EXIT);

    TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));
    TEST_ASSERT_TRUE(ZrParser_SemanticFlow_Analyze(
            g_state, &function, cfg, &result));
    facts = ZrParser_SemanticFlow_BlockFacts(&result, entryBlock);
    TEST_ASSERT_NOT_NULL(facts);
    flowState = ZrParser_SemanticFlow_PlaceState(facts, parentPlace, ZR_FALSE);
    TEST_ASSERT_NOT_NULL(flowState);
    TEST_ASSERT_EQUAL_INT(
            ZR_SEMANTIC_INITIALIZATION_MAYBE_INITIALIZED,
            flowState->initialization);
    flowState = ZrParser_SemanticFlow_PlaceState(facts, fieldPlaces[0], ZR_FALSE);
    TEST_ASSERT_EQUAL_INT(
            ZR_SEMANTIC_INITIALIZATION_INITIALIZED,
            flowState->initialization);
    flowState = ZrParser_SemanticFlow_PlaceState(facts, fieldPlaces[1], ZR_FALSE);
    TEST_ASSERT_EQUAL_INT(
            ZR_SEMANTIC_INITIALIZATION_UNINITIALIZED,
            flowState->initialization);
    TEST_ASSERT_TRUE(ZrParser_SemanticFlow_BuildInitializedPlaceBitmap(
            facts,
            fieldPlaces,
            ZR_ARRAY_COUNT(fieldPlaces),
            initializedFields,
            ZR_ARRAY_COUNT(initializedFields)));
    TEST_ASSERT_EQUAL_HEX64(UINT64_C(1), initializedFields[0]);

    facts = ZrParser_SemanticFlow_BlockFacts(&result, commitBlock);
    TEST_ASSERT_NOT_NULL(facts);
    flowState = ZrParser_SemanticFlow_PlaceState(facts, parentPlace, ZR_FALSE);
    TEST_ASSERT_EQUAL_INT(
            ZR_SEMANTIC_INITIALIZATION_INITIALIZED,
            flowState->initialization);
    TEST_ASSERT_TRUE(ZrParser_SemanticFlow_BuildInitializedPlaceBitmap(
            facts,
            fieldPlaces,
            ZR_ARRAY_COUNT(fieldPlaces),
            initializedFields,
            ZR_ARRAY_COUNT(initializedFields)));
    TEST_ASSERT_EQUAL_HEX64(UINT64_C(3), initializedFields[0]);

    ZrParser_SemanticFlowResult_Free(g_state, &result);
    ZrParser_SemanticIrFunction_Free(g_state, &function);
}

static void test_field_initialize_rejects_non_projected_destination(void) {
    SZrSemanticIrFunction function;
    SZrParserPlaceBase base;
    SZrSemanticIrInstructionSpec spec;
    TZrPlaceId placeId;
    TZrValueId valueId;

    ZrParser_SemanticIrFunction_Init(g_state, &function, 37U, 38U);
    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_LOCAL;
    base.identity = 370U;
    placeId = ZrParser_SemanticIr_AddLocal(
            &function, 370U, &base, 50U, empty_range(), ZR_FALSE);
    valueId = ZrParser_SemanticIr_AddValue(&function, 50U, empty_range());
    spec = instruction_spec(
            ZR_SEMANTIC_IR_FIELD_INITIALIZE,
            placeId,
            valueId,
            ZR_VALUE_ID_INVALID,
            50U);
    emit_instruction(&function, spec);
    TEST_ASSERT_FALSE(ZrParser_SemanticIr_Validate(&function));
    ZrParser_SemanticIrFunction_Free(g_state, &function);
}

static void test_flow_join_keeps_dimensions_separate_and_reports_negative_uses(void) {
    SZrSemanticIrFunction function;
    SZrSemanticFlowResult result;
    SZrParserPlaceBase base;
    SZrParserCfg *cfg;
    SZrSemanticIrInstructionSpec spec;
    const SZrSemanticBlockFlowFacts *joinFacts;
    const SZrSemanticPlaceFlowState *state;
    TZrPlaceId initPlace;
    TZrPlaceId movePlace;
    TZrPlaceId loanPlace;
    TZrPlaceId escapePlace;
    TZrValueId valueId;
    TZrRegionId regionId;
    TZrLoanId sharedLoanId;
    TZrLoanId mutableLoanId;
    TZrLoanId escapingLoanId;
    TZrUInt32 entryBlock;
    TZrUInt32 thenBlock;
    TZrUInt32 elseBlock;
    TZrUInt32 joinBlock;
    TZrUInt32 exitBlock;

    ZrParser_SemanticIrFunction_Init(g_state, &function, 21U, 22U);
    cfg = &function.cfg;
    ZrParser_SemanticFlowResult_Init(g_state, &result);

    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_LOCAL;
    base.identity = 201U;
    initPlace = ZrParser_SemanticIr_AddLocal(
            &function, 201U, &base, 5U, empty_range(), ZR_FALSE);
    base.identity = 202U;
    movePlace = ZrParser_SemanticIr_AddLocal(
            &function, 202U, &base, 5U, empty_range(), ZR_FALSE);
    base.identity = 203U;
    loanPlace = ZrParser_SemanticIr_AddLocal(
            &function, 203U, &base, 5U, empty_range(), ZR_FALSE);
    base.identity = 204U;
    escapePlace = ZrParser_SemanticIr_AddLocal(
            &function, 204U, &base, 5U, empty_range(), ZR_FALSE);
    valueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    TEST_ASSERT_NOT_EQUAL(ZR_VALUE_ID_INVALID, valueId);
    regionId = ZrParser_SemanticIr_AddRegion(
            &function,
            ZR_SEMANTIC_REGION_ID_INVALID,
            ZR_SEMANTIC_ESCAPE_FUNCTION,
            empty_range());
    TEST_ASSERT_EQUAL_UINT32(1U, regionId);

    sharedLoanId = ZrParser_SemanticIr_AddLoan(
            &function,
            loanPlace,
            ZR_SEMANTIC_LOAN_SHARED,
            regionId,
            empty_range(),
            empty_range(),
            valueId);
    mutableLoanId = ZrParser_SemanticIr_AddLoan(
            &function,
            loanPlace,
            ZR_SEMANTIC_LOAN_MUTABLE,
            regionId,
            empty_range(),
            empty_range(),
            valueId);
    escapingLoanId = ZrParser_SemanticIr_AddLoan(
            &function,
            escapePlace,
            ZR_SEMANTIC_LOAN_SHARED,
            regionId,
            empty_range(),
            empty_range(),
            valueId);

    spec = instruction_spec(ZR_SEMANTIC_IR_INITIALIZE, movePlace, valueId, 0U, 5U);
    emit_instruction(&function, spec);
    spec = instruction_spec(ZR_SEMANTIC_IR_INITIALIZE, loanPlace, valueId, 0U, 5U);
    emit_instruction(&function, spec);
    spec = instruction_spec(ZR_SEMANTIC_IR_INITIALIZE, escapePlace, valueId, 0U, 5U);
    emit_instruction(&function, spec);

    spec = instruction_spec(ZR_SEMANTIC_IR_INITIALIZE, initPlace, valueId, 0U, 5U);
    emit_instruction(&function, spec);
    spec = instruction_spec(ZR_SEMANTIC_IR_MOVE, movePlace, 0U,
                            ZrParser_SemanticIr_AddValue(&function, 5U, empty_range()), 5U);
    emit_instruction(&function, spec);
    spec = instruction_spec(ZR_SEMANTIC_IR_BORROW_SHARED, loanPlace, 0U,
                            ZrParser_SemanticIr_AddValue(&function, 5U, empty_range()), 5U);
    spec.loanId = sharedLoanId;
    emit_instruction(&function, spec);
    spec = instruction_spec(ZR_SEMANTIC_IR_CALL_TYPED, escapePlace, valueId, 0U, 5U);
    spec.escape = ZR_SEMANTIC_ESCAPE_CALLER;
    emit_instruction(&function, spec);

    spec = instruction_spec(ZR_SEMANTIC_IR_LOAD, initPlace, 0U,
                            ZrParser_SemanticIr_AddValue(&function, 5U, empty_range()), 5U);
    emit_instruction(&function, spec);
    spec = instruction_spec(ZR_SEMANTIC_IR_COPY, movePlace, 0U,
                            ZrParser_SemanticIr_AddValue(&function, 5U, empty_range()), 5U);
    emit_instruction(&function, spec);
    spec = instruction_spec(ZR_SEMANTIC_IR_BORROW_MUT, loanPlace, 0U,
                            ZrParser_SemanticIr_AddValue(&function, 5U, empty_range()), 5U);
    spec.loanId = mutableLoanId;
    emit_instruction(&function, spec);
    spec = instruction_spec(ZR_SEMANTIC_IR_BORROW_SHARED, escapePlace, 0U,
                            ZrParser_SemanticIr_AddValue(&function, 5U, empty_range()), 5U);
    spec.loanId = escapingLoanId;
    emit_instruction(&function, spec);

    entryBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_ENTRY);
    thenBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_STATEMENT);
    elseBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_STATEMENT);
    joinBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_JOIN);
    exitBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_EXIT);
    cfg->entryBlockId = entryBlock;
    cfg->exitBlockId = exitBlock;
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, entryBlock, thenBlock, ZR_PARSER_CFG_EDGE_TRUE_BRANCH, ZR_NULL));
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, entryBlock, elseBlock, ZR_PARSER_CFG_EDGE_FALSE_BRANCH, ZR_NULL));
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, thenBlock, joinBlock, ZR_PARSER_CFG_EDGE_NORMAL, ZR_NULL));
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, elseBlock, joinBlock, ZR_PARSER_CFG_EDGE_NORMAL, ZR_NULL));
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, joinBlock, exitBlock, ZR_PARSER_CFG_EDGE_RETURN, ZR_NULL));

    bind_block(&function, cfg, entryBlock, 0U, 3U, ZR_PARSER_CFG_TERMINATOR_BRANCH);
    bind_block(&function, cfg, thenBlock, 3U, 4U, ZR_PARSER_CFG_TERMINATOR_NONE);
    bind_block(&function, cfg, elseBlock, 7U, 0U, ZR_PARSER_CFG_TERMINATOR_NONE);
    bind_block(&function, cfg, joinBlock, 7U, 4U, ZR_PARSER_CFG_TERMINATOR_RETURN);
    bind_block(&function, cfg, exitBlock, 11U, 0U, ZR_PARSER_CFG_TERMINATOR_EXIT);

    TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));
    TEST_ASSERT_TRUE(ZrParser_SemanticFlow_Analyze(
            g_state, &function, cfg, &result));
    joinFacts = ZrParser_SemanticFlow_BlockFacts(&result, joinBlock);
    TEST_ASSERT_NOT_NULL(joinFacts);

    state = ZrParser_SemanticFlow_PlaceState(joinFacts, initPlace, ZR_TRUE);
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_EQUAL_INT(
            ZR_SEMANTIC_INITIALIZATION_MAYBE_INITIALIZED,
            state->initialization);
    state = ZrParser_SemanticFlow_PlaceState(joinFacts, movePlace, ZR_TRUE);
    TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_AVAILABILITY_MAYBE_MOVED, state->availability);
    state = ZrParser_SemanticFlow_PlaceState(joinFacts, loanPlace, ZR_TRUE);
    TEST_ASSERT_EQUAL_UINT64(1U, state->borrowing.sharedLoanIds.length);
    state = ZrParser_SemanticFlow_PlaceState(joinFacts, escapePlace, ZR_TRUE);
    TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_ESCAPE_CALLER, state->escape);

    TEST_ASSERT_TRUE(ZrParser_SemanticFlow_HasDiagnostic(
            &result, ZR_SEMANTIC_FLOW_MAYBE_UNINITIALIZED, initPlace));
    TEST_ASSERT_TRUE(ZrParser_SemanticFlow_HasDiagnostic(
            &result, ZR_SEMANTIC_FLOW_MAYBE_MOVED, movePlace));
    TEST_ASSERT_TRUE(ZrParser_SemanticFlow_HasDiagnostic(
            &result, ZR_SEMANTIC_FLOW_LOAN_CONFLICT, loanPlace));
    TEST_ASSERT_TRUE(ZrParser_SemanticFlow_HasDiagnostic(
            &result, ZR_SEMANTIC_FLOW_ESCAPE_VIOLATION, escapePlace));

    ZrParser_SemanticFlowResult_Free(g_state, &result);
    ZrParser_SemanticIrFunction_Free(g_state, &function);
}

static void test_store_restores_moved_place_and_end_loan_restores_read_access(void) {
    SZrSemanticIrFunction function;
    SZrSemanticFlowResult result;
    SZrParserPlaceBase base;
    SZrSemanticIrInstructionSpec spec;
    const SZrSemanticBlockFlowFacts *entryFacts;
    const SZrSemanticPlaceFlowState *state;
    const SZrSemanticFlowDiagnostic *diagnostic;
    TZrPlaceId placeId;
    TZrValueId sourceValueId;
    TZrValueId movedValueId;
    TZrValueId borrowedValueId;
    TZrValueId firstLoadValueId;
    TZrValueId secondLoadValueId;
    TZrRegionId regionId;
    TZrLoanId loanId;
    TZrSemanticInstructionId conflictingLoadId;
    TZrUInt32 entryBlock;
    TZrUInt32 exitBlock;
    SZrParserCfg *cfg;

    ZrParser_SemanticIrFunction_Init(g_state, &function, 31U, 32U);
    ZrParser_SemanticFlowResult_Init(g_state, &result);
    cfg = &function.cfg;
    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_LOCAL;
    base.identity = 301U;
    placeId = ZrParser_SemanticIr_AddLocal(
            &function, 301U, &base, 5U, empty_range(), ZR_FALSE);
    sourceValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    movedValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    borrowedValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    firstLoadValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    secondLoadValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    regionId = ZrParser_SemanticIr_AddRegion(
            &function,
            ZR_SEMANTIC_REGION_ID_INVALID,
            ZR_SEMANTIC_ESCAPE_FUNCTION,
            empty_range());
    loanId = ZrParser_SemanticIr_AddLoan(
            &function,
            placeId,
            ZR_SEMANTIC_LOAN_MUTABLE,
            regionId,
            empty_range(),
            empty_range(),
            borrowedValueId);

    spec = instruction_spec(
            ZR_SEMANTIC_IR_INITIALIZE, placeId, sourceValueId, 0U, 5U);
    emit_instruction(&function, spec);
    spec = instruction_spec(
            ZR_SEMANTIC_IR_MOVE, placeId, 0U, movedValueId, 5U);
    emit_instruction(&function, spec);
    spec = instruction_spec(
            ZR_SEMANTIC_IR_STORE, placeId, sourceValueId, 0U, 5U);
    emit_instruction(&function, spec);
    spec = instruction_spec(
            ZR_SEMANTIC_IR_BORROW_MUT, placeId, 0U, borrowedValueId, 5U);
    spec.loanId = loanId;
    spec.regionId = regionId;
    emit_instruction(&function, spec);
    spec = instruction_spec(
            ZR_SEMANTIC_IR_LOAD, placeId, 0U, firstLoadValueId, 5U);
    conflictingLoadId = emit_instruction(&function, spec);
    spec = instruction_spec(
            ZR_SEMANTIC_IR_END_LOAN, placeId, 0U, 0U, 5U);
    spec.loanId = loanId;
    spec.regionId = regionId;
    emit_instruction(&function, spec);
    spec = instruction_spec(
            ZR_SEMANTIC_IR_LOAD, placeId, 0U, secondLoadValueId, 5U);
    emit_instruction(&function, spec);

    entryBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_ENTRY);
    exitBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_EXIT);
    cfg->entryBlockId = entryBlock;
    cfg->exitBlockId = exitBlock;
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, entryBlock, exitBlock, ZR_PARSER_CFG_EDGE_RETURN, ZR_NULL));
    bind_block(&function, cfg, entryBlock, 0U, 7U, ZR_PARSER_CFG_TERMINATOR_RETURN);
    bind_block(&function, cfg, exitBlock, 7U, 0U, ZR_PARSER_CFG_TERMINATOR_EXIT);

    TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));
    TEST_ASSERT_TRUE(ZrParser_SemanticFlow_Analyze(
            g_state, &function, cfg, &result));
    entryFacts = ZrParser_SemanticFlow_BlockFacts(&result, entryBlock);
    TEST_ASSERT_NOT_NULL(entryFacts);
    state = ZrParser_SemanticFlow_PlaceState(entryFacts, placeId, ZR_FALSE);
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_EQUAL_INT(
            ZR_SEMANTIC_INITIALIZATION_INITIALIZED, state->initialization);
    TEST_ASSERT_EQUAL_INT(
            ZR_SEMANTIC_AVAILABILITY_AVAILABLE, state->availability);
    TEST_ASSERT_EQUAL_UINT32(
            ZR_SEMANTIC_LOAN_ID_INVALID, state->borrowing.mutableLoanId);
    TEST_ASSERT_EQUAL_UINT64(1U, result.diagnostics.length);
    diagnostic = (const SZrSemanticFlowDiagnostic *)ZrCore_Array_Get(
            &result.diagnostics, 0U);
    TEST_ASSERT_NOT_NULL(diagnostic);
    TEST_ASSERT_EQUAL_INT(
            ZR_SEMANTIC_FLOW_LOAN_CONFLICT, diagnostic->kind);
    TEST_ASSERT_EQUAL_UINT32(conflictingLoadId, diagnostic->instructionId);

    ZrParser_SemanticFlowResult_Free(g_state, &result);
    ZrParser_SemanticIrFunction_Free(g_state, &function);
}

static void test_place_load_extends_stored_loan_liveness_across_exclusive_access(void) {
    static const struct {
        EZrSemanticIrOpcode exclusiveOpcode;
        EZrSemanticOwnershipOperation ownershipOperation;
        TZrBool hasLaterAliasLoad;
        TZrBool expectsConflict;
    } cases[] = {
        { ZR_SEMANTIC_IR_DROP, ZR_SEMANTIC_OWNERSHIP_NONE, ZR_TRUE, ZR_TRUE },
        { ZR_SEMANTIC_IR_MOVE, ZR_SEMANTIC_OWNERSHIP_NONE, ZR_TRUE, ZR_TRUE },
        { ZR_SEMANTIC_IR_OWN_CONSTRUCT,
          ZR_SEMANTIC_OWNERSHIP_SHARE,
          ZR_TRUE,
          ZR_TRUE },
        { ZR_SEMANTIC_IR_DROP, ZR_SEMANTIC_OWNERSHIP_NONE, ZR_FALSE, ZR_FALSE },
    };

    for (TZrSize caseIndex = 0U;
         caseIndex < ZR_ARRAY_COUNT(cases);
         caseIndex++) {
        SZrSemanticIrFunction function;
        SZrSemanticFlowResult result;
        SZrParserPlaceBase base;
        SZrSemanticIrInstructionSpec spec;
        SZrParserCfg *cfg;
        TZrPlaceId ownerPlace;
        TZrPlaceId aliasPlace;
        TZrValueId ownerValue;
        TZrValueId borrowedValue;
        TZrValueId movedValue;
        TZrValueId loadValue;
        TZrRegionId regionId;
        TZrLoanId loanId;
        TZrUInt32 entryBlock;
        TZrUInt32 exitBlock;
        TZrUInt32 instructionCount =
                cases[caseIndex].hasLaterAliasLoad ? 5U : 4U;

        ZrParser_SemanticIrFunction_Init(
                g_state, &function, 51U, (TZrSymbolId)(52U + caseIndex));
        ZrParser_SemanticFlowResult_Init(g_state, &result);
        cfg = &function.cfg;

        memset(&base, 0, sizeof(base));
        base.kind = ZR_PARSER_PLACE_BASE_LOCAL;
        base.identity = 501U;
        ownerPlace = ZrParser_SemanticIr_AddLocal(
                &function, 501U, &base, 5U, empty_range(), ZR_FALSE);
        base.identity = 502U;
        aliasPlace = ZrParser_SemanticIr_AddLocal(
                &function, 502U, &base, 5U, empty_range(), ZR_FALSE);
        TEST_ASSERT_NOT_EQUAL(ZR_PLACE_ID_INVALID, ownerPlace);
        TEST_ASSERT_NOT_EQUAL(ZR_PLACE_ID_INVALID, aliasPlace);

        ownerValue = ZrParser_SemanticIr_AddValue(
                &function, 5U, empty_range());
        borrowedValue = ZrParser_SemanticIr_AddValue(
                &function, 5U, empty_range());
        movedValue = ZrParser_SemanticIr_AddValue(
                &function, 5U, empty_range());
        loadValue = ZrParser_SemanticIr_AddValue(
                &function, 5U, empty_range());
        regionId = ZrParser_SemanticIr_AddRegion(
                &function,
                ZR_SEMANTIC_REGION_ID_INVALID,
                ZR_SEMANTIC_ESCAPE_FUNCTION,
                empty_range());
        loanId = ZrParser_SemanticIr_AddLoan(
                &function,
                ownerPlace,
                ZR_SEMANTIC_LOAN_SHARED,
                regionId,
                empty_range(),
                empty_range(),
                borrowedValue);
        TEST_ASSERT_NOT_EQUAL(ZR_SEMANTIC_LOAN_ID_INVALID, loanId);

        spec = instruction_spec(
                ZR_SEMANTIC_IR_INITIALIZE,
                ownerPlace,
                ownerValue,
                ZR_VALUE_ID_INVALID,
                5U);
        emit_instruction(&function, spec);
        spec = instruction_spec(
                ZR_SEMANTIC_IR_BORROW_SHARED,
                ownerPlace,
                ZR_VALUE_ID_INVALID,
                borrowedValue,
                5U);
        spec.loanId = loanId;
        spec.regionId = regionId;
        emit_instruction(&function, spec);
        spec = instruction_spec(
                ZR_SEMANTIC_IR_INITIALIZE,
                aliasPlace,
                borrowedValue,
                ZR_VALUE_ID_INVALID,
                5U);
        emit_instruction(&function, spec);
        spec = instruction_spec(
                cases[caseIndex].exclusiveOpcode,
                ownerPlace,
                ownerValue,
                (cases[caseIndex].exclusiveOpcode == ZR_SEMANTIC_IR_MOVE ||
                 cases[caseIndex].exclusiveOpcode == ZR_SEMANTIC_IR_OWN_CONSTRUCT)
                        ? movedValue
                        : ZR_VALUE_ID_INVALID,
                5U);
        spec.ownershipOperation = cases[caseIndex].ownershipOperation;
        emit_instruction(&function, spec);
        if (cases[caseIndex].hasLaterAliasLoad) {
            spec = instruction_spec(
                    ZR_SEMANTIC_IR_LOAD,
                    aliasPlace,
                    ZR_VALUE_ID_INVALID,
                    loadValue,
                    5U);
            emit_instruction(&function, spec);
        }

        entryBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_ENTRY);
        exitBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_EXIT);
        cfg->entryBlockId = entryBlock;
        cfg->exitBlockId = exitBlock;
        TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
                cfg,
                entryBlock,
                exitBlock,
                ZR_PARSER_CFG_EDGE_RETURN,
                ZR_NULL));
        bind_block(
                &function,
                cfg,
                entryBlock,
                0U,
                instructionCount,
                ZR_PARSER_CFG_TERMINATOR_RETURN);
        bind_block(
                &function,
                cfg,
                exitBlock,
                instructionCount,
                0U,
                ZR_PARSER_CFG_TERMINATOR_EXIT);

        TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));
        TEST_ASSERT_TRUE(ZrParser_SemanticFlow_Analyze(
                g_state, &function, cfg, &result));
        TEST_ASSERT_EQUAL_INT(
                cases[caseIndex].expectsConflict,
                ZrParser_SemanticFlow_HasDiagnostic(
                        &result,
                        ZR_SEMANTIC_FLOW_LOAN_CONFLICT,
                        ownerPlace));

        ZrParser_SemanticFlowResult_Free(g_state, &result);
        ZrParser_SemanticIrFunction_Free(g_state, &function);
    }
}

static void test_joined_mutable_loans_end_after_conservative_path_conflict(void) {
    SZrSemanticIrFunction function;
    SZrSemanticFlowResult result;
    SZrParserPlaceBase base;
    SZrSemanticIrInstructionSpec spec;
    const SZrSemanticBlockFlowFacts *joinFacts;
    const SZrSemanticPlaceFlowState *state;
    TZrPlaceId placeId;
    TZrValueId sourceValueId;
    TZrValueId firstBorrowValueId;
    TZrValueId secondBorrowValueId;
    TZrValueId loadValueId;
    TZrRegionId regionId;
    TZrLoanId firstLoanId;
    TZrLoanId secondLoanId;
    TZrUInt32 entryBlock;
    TZrUInt32 thenBlock;
    TZrUInt32 elseBlock;
    TZrUInt32 joinBlock;
    TZrUInt32 exitBlock;
    SZrParserCfg *cfg;

    ZrParser_SemanticIrFunction_Init(g_state, &function, 41U, 42U);
    ZrParser_SemanticFlowResult_Init(g_state, &result);
    cfg = &function.cfg;
    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_LOCAL;
    base.identity = 401U;
    placeId = ZrParser_SemanticIr_AddLocal(
            &function, 401U, &base, 5U, empty_range(), ZR_FALSE);
    sourceValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    firstBorrowValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    secondBorrowValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    loadValueId = ZrParser_SemanticIr_AddValue(&function, 5U, empty_range());
    regionId = ZrParser_SemanticIr_AddRegion(
            &function,
            ZR_SEMANTIC_REGION_ID_INVALID,
            ZR_SEMANTIC_ESCAPE_FUNCTION,
            empty_range());
    firstLoanId = ZrParser_SemanticIr_AddLoan(
            &function,
            placeId,
            ZR_SEMANTIC_LOAN_MUTABLE,
            regionId,
            empty_range(),
            empty_range(),
            firstBorrowValueId);
    secondLoanId = ZrParser_SemanticIr_AddLoan(
            &function,
            placeId,
            ZR_SEMANTIC_LOAN_MUTABLE,
            regionId,
            empty_range(),
            empty_range(),
            secondBorrowValueId);

    spec = instruction_spec(
            ZR_SEMANTIC_IR_INITIALIZE, placeId, sourceValueId, 0U, 5U);
    emit_instruction(&function, spec);
    spec = instruction_spec(
            ZR_SEMANTIC_IR_BORROW_MUT, placeId, 0U, firstBorrowValueId, 5U);
    spec.loanId = firstLoanId;
    spec.regionId = regionId;
    emit_instruction(&function, spec);
    spec = instruction_spec(
            ZR_SEMANTIC_IR_BORROW_MUT, placeId, 0U, secondBorrowValueId, 5U);
    spec.loanId = secondLoanId;
    spec.regionId = regionId;
    emit_instruction(&function, spec);
    spec = instruction_spec(
            ZR_SEMANTIC_IR_END_LOAN, placeId, 0U, 0U, 5U);
    spec.loanId = firstLoanId;
    spec.regionId = regionId;
    emit_instruction(&function, spec);
    spec = instruction_spec(
            ZR_SEMANTIC_IR_LOAD, placeId, 0U, loadValueId, 5U);
    emit_instruction(&function, spec);

    entryBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_ENTRY);
    thenBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_STATEMENT);
    elseBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_STATEMENT);
    joinBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_JOIN);
    exitBlock = append_block(cfg, ZR_PARSER_CFG_BLOCK_EXIT);
    cfg->entryBlockId = entryBlock;
    cfg->exitBlockId = exitBlock;
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, entryBlock, thenBlock, ZR_PARSER_CFG_EDGE_TRUE_BRANCH, ZR_NULL));
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, entryBlock, elseBlock, ZR_PARSER_CFG_EDGE_FALSE_BRANCH, ZR_NULL));
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, thenBlock, joinBlock, ZR_PARSER_CFG_EDGE_NORMAL, ZR_NULL));
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, elseBlock, joinBlock, ZR_PARSER_CFG_EDGE_NORMAL, ZR_NULL));
    TEST_ASSERT_TRUE(ZrParser_Cfg_Connect(
            cfg, joinBlock, exitBlock, ZR_PARSER_CFG_EDGE_RETURN, ZR_NULL));
    bind_block(&function, cfg, entryBlock, 0U, 1U, ZR_PARSER_CFG_TERMINATOR_BRANCH);
    bind_block(&function, cfg, thenBlock, 1U, 1U, ZR_PARSER_CFG_TERMINATOR_NONE);
    bind_block(&function, cfg, elseBlock, 2U, 1U, ZR_PARSER_CFG_TERMINATOR_NONE);
    bind_block(&function, cfg, joinBlock, 3U, 2U, ZR_PARSER_CFG_TERMINATOR_RETURN);
    bind_block(&function, cfg, exitBlock, 5U, 0U, ZR_PARSER_CFG_TERMINATOR_EXIT);

    TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));
    TEST_ASSERT_TRUE(ZrParser_SemanticFlow_Analyze(
            g_state, &function, cfg, &result));
    joinFacts = ZrParser_SemanticFlow_BlockFacts(&result, joinBlock);
    TEST_ASSERT_NOT_NULL(joinFacts);
    state = ZrParser_SemanticFlow_PlaceState(joinFacts, placeId, ZR_FALSE);
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_EQUAL_UINT32(
            ZR_SEMANTIC_LOAN_ID_INVALID, state->borrowing.mutableLoanId);
    TEST_ASSERT_TRUE(ZrParser_SemanticFlow_HasDiagnostic(
            &result, ZR_SEMANTIC_FLOW_LOAN_CONFLICT, placeId));

    ZrParser_SemanticFlowResult_Free(g_state, &result);
    ZrParser_SemanticIrFunction_Free(g_state, &function);
}

static void test_compiler_ownership_lowering_records_explicit_semantic_operation(void) {
    static const TZrChar source[] =
            "resource class Value {}\n"
            "var owner = own Value();\n"
            "var shared = share(owner);\n"
            "var borrowed: ref readonly Value = ref shared;\n"
            "var memberBorrowed: ref readonly Value = ref shared;\n";
    SZrString *sourceName =
            ZrCore_String_Create(g_state, "pre_semantic_ownership.zr", 25U);
    SZrAstNode *ast = ZrParser_Parse(
            g_state, source, sizeof(source) - 1U, sourceName);
    SZrCompilerState compiler;
    const SZrSemanticIrFunction *function;
    const SZrSemanticIrInstruction *ownConstruct = ZR_NULL;
    const SZrSemanticIrInstruction *borrowShared = ZR_NULL;
    TZrSize borrowSharedCount = 0U;
    TZrSize index;

    TEST_ASSERT_NOT_NULL(ast);
    TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
    TEST_ASSERT_NOT_NULL(ast->data.script.statements);

    ZrParser_CompilerState_Init(&compiler, g_state);
    compiler.currentAst = ast;
    compiler.currentFunction = ZrCore_Function_New(g_state);
    TEST_ASSERT_NOT_NULL(compiler.currentFunction);

    for (index = 0; index < ast->data.script.statements->count; index++) {
        SZrAstNode *statement = ast->data.script.statements->nodes[index];
        if (statement->type == ZR_AST_CLASS_DECLARATION) {
            ZrParser_Compiler_CompileClassDeclaration(&compiler, statement);
        } else {
            ZrParser_Statement_Compile(&compiler, statement);
        }
    }

    TEST_ASSERT_FALSE(compiler.hasError);
    TEST_ASSERT_TRUE(ZrParser_Compiler_ValidatePreSemanticIr(&compiler));
    function = ZrParser_Compiler_PreSemanticIr(&compiler);
    TEST_ASSERT_NOT_NULL(function);
    for (index = 0; index < function->instructions.length; index++) {
        const SZrSemanticIrInstruction *instruction =
                ZrParser_SemanticIr_InstructionAt(function, index);
        TEST_ASSERT_NOT_NULL(instruction);
        if (instruction->opcode == ZR_SEMANTIC_IR_OWN_CONSTRUCT &&
            instruction->ownershipOperation == ZR_SEMANTIC_OWNERSHIP_UNIQUE) {
            ownConstruct = instruction;
        } else if (instruction->opcode == ZR_SEMANTIC_IR_BORROW_SHARED) {
            borrowShared = instruction;
            borrowSharedCount++;
        }
    }
    TEST_ASSERT_NOT_NULL(ownConstruct);
    TEST_ASSERT_EQUAL_INT(
            ZR_SEMANTIC_OWNERSHIP_UNIQUE,
            ownConstruct->ownershipOperation);
    TEST_ASSERT_NOT_NULL(borrowShared);
    TEST_ASSERT_EQUAL_UINT64(2U, borrowSharedCount);
    TEST_ASSERT_NOT_EQUAL(
            ZR_SEMANTIC_LOAN_ID_INVALID, borrowShared->loanId);
    TEST_ASSERT_EQUAL_INT(
            ZR_SEMANTIC_LOAN_SHARED,
            ZrParser_SemanticIr_Loan(function, borrowShared->loanId)->access);

    ZrCore_Function_Free(g_state, compiler.currentFunction);
    compiler.currentFunction = ZR_NULL;
    ZrParser_CompilerState_Free(&compiler);
    ZrParser_Ast_Free(g_state, ast);
}

static void test_into_gc_semantic_operation_preserves_source_place_identity(void) {
    SZrSemanticIrFunction function;
    SZrParserPlaceBase base;
    SZrSemanticIrInstructionSpec spec;
    TZrPlaceId placeId;
    TZrValueId sourceValueId;
    TZrValueId resultValueId;
    TZrSemanticInstructionId instructionId;
    const SZrSemanticIrInstruction *instruction;

    ZrParser_SemanticIrFunction_Init(g_state, &function, 41u, 42u);
    memset(&base, 0, sizeof(base));
    base.kind = ZR_PARSER_PLACE_BASE_LOCAL;
    base.identity = 701u;
    placeId = ZrParser_SemanticIr_AddLocal(
            &function, 701u, &base, 5u, empty_range(), ZR_FALSE);
    sourceValueId = ZrParser_SemanticIr_AddValue(
            &function, 5u, empty_range());
    resultValueId = ZrParser_SemanticIr_AddValue(
            &function, 5u, empty_range());
    TEST_ASSERT_NOT_EQUAL(ZR_PLACE_ID_INVALID, placeId);
    TEST_ASSERT_NOT_EQUAL(ZR_VALUE_ID_INVALID, sourceValueId);
    TEST_ASSERT_NOT_EQUAL(ZR_VALUE_ID_INVALID, resultValueId);

    spec = instruction_spec(
            ZR_SEMANTIC_IR_OWN_CONSTRUCT,
            placeId,
            sourceValueId,
            resultValueId,
            5u);
    spec.ownershipOperation = ZR_SEMANTIC_OWNERSHIP_INTO_GC_BOX;
    instructionId = emit_instruction(&function, spec);
    TEST_ASSERT_TRUE(ZrParser_SemanticIr_Validate(&function));
    instruction = ZrParser_SemanticIr_InstructionAt(
            &function, (TZrSize)instructionId - 1u);
    TEST_ASSERT_NOT_NULL(instruction);
    TEST_ASSERT_EQUAL_INT(
            ZR_SEMANTIC_OWNERSHIP_INTO_GC_BOX,
            instruction->ownershipOperation);
    TEST_ASSERT_EQUAL_UINT32(placeId, instruction->placeId);
    TEST_ASSERT_EQUAL_UINT32(sourceValueId, instruction->valueId);
    TEST_ASSERT_EQUAL_UINT32(resultValueId, instruction->resultValueId);

    ZrParser_SemanticIrFunction_Free(g_state, &function);
}

#include "test_pre_semantic_ir_source_cfg.inc"
#include "test_pre_semantic_ir_loop_exit_cfg.inc"
#include "test_pre_semantic_ir_foreach_cfg.inc"
#include "test_pre_semantic_ir_infinite_for_cfg.inc"
#include "test_pre_semantic_ir_optional_value.inc"
#include "test_pre_semantic_ir_callable_isolation.inc"
#include "test_pre_semantic_ir_optional_nested_call.inc"
#include "test_pre_semantic_ir_general_call.inc"
#include "test_pre_semantic_ir_exception_fallback.inc"
#include "test_pre_semantic_ir_catch_assignment.inc"
#include "test_pre_semantic_ir_typed_catch.inc"
#include "test_pre_semantic_ir_multi_catch.inc"
#include "test_pre_semantic_ir_catch_name_preflight.inc"
#include "test_pre_semantic_ir_catch_abrupt.inc"
#include "test_pre_semantic_ir_throw_cfg.inc"
#include "test_pre_semantic_ir_return_cfg.inc"
#include "test_pre_semantic_ir_branch_exit_cfg.inc"
#include "test_pre_semantic_ir_dynamic_object_local.inc"

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_pre_semantic_ir_opcode_golden_covers_supported_families);
    RUN_TEST(test_value_construct_requires_destination_place_and_constructor_identity);
    RUN_TEST(test_type_test_requires_canonical_match_type_identity);
    RUN_TEST(test_semantic_result_has_one_definition);
    RUN_TEST(test_compiler_emits_validated_pre_semantic_ir_before_exec_sidecar);
    RUN_TEST(test_source_if_emits_typed_semantic_control_flow);
    RUN_TEST(test_nested_source_if_covers_each_instruction_once);
    RUN_TEST(test_source_while_emits_typed_backedge_cfg);
    RUN_TEST(test_source_while_break_targets_loop_join);
    RUN_TEST(test_source_while_continue_targets_loop_header);
    RUN_TEST(test_source_while_linear_prefix_can_continue);
    RUN_TEST(test_source_for_emits_typed_condition_body_step_cfg);
    RUN_TEST(test_source_for_continue_targets_step_cfg);
    RUN_TEST(test_unreachable_after_loop_exit_blocks_later_cfg_startup);
    RUN_TEST(test_suppressed_loop_exit_blocks_later_call_cfg);
    RUN_TEST(test_source_infinite_for_break_targets_join_cfg);
    RUN_TEST(test_source_for_break_targets_join_cfg);
    RUN_TEST(test_conditioned_for_nonterminal_continue_keeps_fallback);
    RUN_TEST(test_conditioned_for_nonterminal_break_keeps_fallback);
    RUN_TEST(test_source_infinite_for_break_preserves_active_call_cfg);
    RUN_TEST(test_source_infinite_for_continue_closes_cycle_cfg);
    RUN_TEST(test_source_infinite_for_fallthrough_closes_cycle_cfg);
    RUN_TEST(test_infinite_for_suffix_variable_keeps_semantic_state_frozen);
    RUN_TEST(test_infinite_for_ownership_suffix_uses_legacy_only_lowering);
    RUN_TEST(test_infinite_for_invalid_declaration_suffix_restores_semantic_ir);
    RUN_TEST(test_infinite_for_nonterminal_continue_abandons_active_call_cfg);
    RUN_TEST(test_source_foreach_emits_iterator_invoke_cycle);
    RUN_TEST(test_source_foreach_binding_flows_through_body);
    RUN_TEST(test_source_foreach_restores_outer_slot_snapshot);
    RUN_TEST(test_source_foreach_preserves_iterable_assignment);
    RUN_TEST(test_source_foreach_break_targets_iterator_join);
    RUN_TEST(test_destructuring_foreach_keeps_legacy_cfg);
    RUN_TEST(test_foreach_nested_unmodeled_condition_keeps_legacy_cfg);
    RUN_TEST(test_dropped_cfg_stays_off_inside_an_open_statement);
    RUN_TEST(test_foreach_cleanup_exit_rolls_back_iterator_cfg);
    RUN_TEST(test_foreach_inferred_body_declaration_keeps_legacy_cfg);
    RUN_TEST(test_foreach_close_contract_keeps_legacy_cfg);
    RUN_TEST(test_unmodeled_foreach_exit_blocks_later_call_cfg);
    RUN_TEST(test_declared_child_loops_do_not_pollute_entry_cfg);
    RUN_TEST(test_unmodeled_loop_arm_keeps_legacy_cfg);
    RUN_TEST(test_late_unmodeled_arm_abandons_partial_source_cfg);
    RUN_TEST(test_nested_untracked_condition_abandons_outer_source_cfg);
    RUN_TEST(test_nested_source_compare_preserves_outer_source_cfg);
    RUN_TEST(test_source_short_circuit_and_emits_rhs_control_flow);
    RUN_TEST(test_source_short_circuit_or_skips_rhs_on_true_edge);
    RUN_TEST(test_source_if_arm_composes_short_circuit_cfg);
    RUN_TEST(test_unmodeled_short_circuit_rhs_keeps_legacy_cfg);
    RUN_TEST(test_source_if_undefined_semantic_condition_falls_back);
    RUN_TEST(test_explicit_scalar_local_keeps_source_cfg_load);
    RUN_TEST(test_unannotated_dynamic_object_local_read_keeps_legacy_cfg);
    RUN_TEST(test_unannotated_dynamic_object_local_store_keeps_legacy_cfg);
    RUN_TEST(test_explicit_scalar_local_store_rematerializes_source_slot);
    RUN_TEST(test_untyped_local_store_does_not_bypass_active_source_cfg);
    RUN_TEST(test_source_optional_call_skips_argument_semantic_effects);
    RUN_TEST(test_source_optional_call_skips_nested_argument_invoke);
    RUN_TEST(test_source_optional_value_merges_present_and_absent_paths);
    RUN_TEST(test_declared_callable_bodies_do_not_leak_semantic_slots);
    RUN_TEST(test_source_optional_field_value_merges_present_and_absent_paths);
    RUN_TEST(test_direct_weak_optional_call_keeps_source_cfg);
    RUN_TEST(test_direct_weak_optional_value_merges_after_guard);
    RUN_TEST(test_unmodeled_weak_optional_value_abandons_source_cfg);
    RUN_TEST(test_unmodeled_optional_value_abandons_partial_source_cfg);
    RUN_TEST(test_optional_getter_value_keeps_conservative_source_cfg);
    RUN_TEST(test_optional_unannotated_field_keeps_conservative_source_cfg);
    RUN_TEST(test_optional_field_chain_keeps_conservative_source_cfg);
    RUN_TEST(test_source_resolved_function_call_emits_typed_invoke_cfg);
    RUN_TEST(test_nested_calls_do_not_restart_abandoned_source_cfg);
    RUN_TEST(test_source_single_catch_all_emits_exception_handler_cfg);
    RUN_TEST(test_source_single_typed_catch_emits_type_dispatch_cfg);
    RUN_TEST(test_source_named_typed_catch_uses_type_dispatch_cfg);
    RUN_TEST(test_source_multiple_typed_catches_emit_ordered_dispatch);
    RUN_TEST(test_source_terminal_catch_all_closes_ordered_dispatch);
    RUN_TEST(test_source_nonterminal_catch_all_keeps_legacy_cfg);
    RUN_TEST(test_source_multiple_catches_discard_all_handlers_after_late_fallback);
    RUN_TEST(test_source_multiple_catches_preserve_local_abrupt_handler);
    RUN_TEST(test_source_catch_payload_initializes_readable_binding);
    RUN_TEST(test_source_catch_flows_payload_through_handler_local);
    RUN_TEST(test_source_catch_captures_simple_argument_before_invoke);
    RUN_TEST(test_source_catch_reads_preinvoke_assignment_value);
    RUN_TEST(test_source_multiple_catches_merge_preinvoke_assignment_value);
    RUN_TEST(test_source_catch_compound_assignment_keeps_legacy_cfg);
    RUN_TEST(test_source_catch_captures_literal_argument_before_invoke);
    RUN_TEST(test_source_catch_local_flow_rejects_hidden_name_bindings);
    RUN_TEST(test_source_catch_direct_rethrow_keeps_normal_continuation);
    RUN_TEST(test_source_catch_direct_return_keeps_normal_continuation);
    RUN_TEST(test_source_catch_binding_return_keeps_normal_continuation);
    RUN_TEST(test_source_catch_abrupt_with_trailing_syntax_keeps_fallback);
    RUN_TEST(test_source_catch_noncanonical_return_keeps_fallback);
    RUN_TEST(test_source_catch_direct_return_with_outer_cleanup_keeps_fallback);
    RUN_TEST(test_source_catch_rethrow_with_outer_cleanup_keeps_fallback);
    RUN_TEST(test_declared_child_catch_return_uses_disposable_fallback);
    RUN_TEST(test_declared_child_try_does_not_pollute_entry_cfg);
    RUN_TEST(test_late_call_fallback_discards_catch_binding_read);
    RUN_TEST(test_unmodeled_try_scope_does_not_start_detached_call_cfg);
    RUN_TEST(test_source_throw_terminates_cfg_and_blocks_unreachable_restart);
    RUN_TEST(test_source_throw_terminates_existing_invoke_cfg);
    RUN_TEST(test_nested_two_throw_arms_preserve_outer_fallthrough_cfg);
    RUN_TEST(test_unmodeled_throw_payload_blocks_later_cfg_startup);
    RUN_TEST(test_source_return_terminates_cfg_and_blocks_unreachable_restart);
    RUN_TEST(test_source_void_return_uses_null_value_terminator);
    RUN_TEST(test_source_return_terminates_existing_invoke_cfg);
    RUN_TEST(test_declared_child_return_does_not_pollute_entry_cfg);
    RUN_TEST(test_nested_two_return_arms_preserve_outer_fallthrough_cfg);
    RUN_TEST(test_unmodeled_return_payload_blocks_later_cfg_startup);
    RUN_TEST(test_finally_return_preserves_precleanup_value);
    RUN_TEST(test_source_if_then_return_preserves_fallthrough_cfg);
    RUN_TEST(test_source_if_else_throw_excludes_interrupted_join);
    RUN_TEST(test_nested_if_return_preserves_outer_fallthrough_cfg);
    RUN_TEST(test_nested_if_throw_preserves_outer_fallthrough_cfg);
    RUN_TEST(test_source_if_two_abrupt_arms_terminate_cfg);
    RUN_TEST(test_nested_total_exit_with_trailing_statement_remains_conservative);
    RUN_TEST(test_declared_child_if_exit_does_not_pollute_entry_cfg);
    RUN_TEST(test_source_if_lowers_place_provenance_to_exec_ir);
    RUN_TEST(test_source_if_isolates_sibling_temporary_values);
    RUN_TEST(test_field_initialization_tracks_partial_parent_and_cleanup_bitmap);
    RUN_TEST(test_field_initialize_rejects_non_projected_destination);
    RUN_TEST(test_flow_join_keeps_dimensions_separate_and_reports_negative_uses);
    RUN_TEST(test_store_restores_moved_place_and_end_loan_restores_read_access);
    RUN_TEST(test_place_load_extends_stored_loan_liveness_across_exclusive_access);
    RUN_TEST(test_joined_mutable_loans_end_after_conservative_path_conflict);
    RUN_TEST(test_compiler_ownership_lowering_records_explicit_semantic_operation);
    RUN_TEST(test_into_gc_semantic_operation_preserves_source_place_identity);
    return UNITY_END();
}
