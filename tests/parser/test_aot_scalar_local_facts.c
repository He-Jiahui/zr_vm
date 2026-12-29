/* Scalar local queries give the same answers with and without the stored facts of a function. */
#include "unity.h"
#include "runtime_support.h"
#include "zr_vm_parser/compiler.h"
#include "backend_aot/backend_aot_c_scalar_locals.h"

#include <string.h>

typedef TZrBool (*SlotQuery)(const SZrAotExecIrFunction *function, TZrUInt32 slot);
typedef TZrBool (*WrittenQuery)(const SZrAotExecIrFunction *function, TZrUInt32 slot, TZrUInt32 instruction);

static const SlotQuery kSlotQueries[] = {
        backend_aot_c_scalar_locals_has_bool_slot,
        backend_aot_c_scalar_locals_has_i64_slot,
        backend_aot_c_scalar_locals_has_u64_slot,
        backend_aot_c_scalar_locals_has_f64_slot,
};
static const WrittenQuery kWrittenQueries[] = {
        backend_aot_c_scalar_locals_bool_value_written_before,
        backend_aot_c_scalar_locals_bool_written_before,
        backend_aot_c_scalar_locals_i64_written_before,
        backend_aot_c_scalar_locals_u64_written_before,
        backend_aot_c_scalar_locals_f64_written_before,
};

static SZrState *g_state;

void setUp(void) {
    g_state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(g_state);
}

void tearDown(void) { ZrTests_Runtime_State_Destroy(g_state); }

static unsigned compare_function(const SZrAotExecIrFunction *stored) {
    SZrAotExecIrFunction plain = *stored;
    TZrUInt32 slotCount = stored->function->stackSize + 2u;
    unsigned positive = 0u;

    TEST_ASSERT_NOT_NULL(stored->scalarLocalFacts);
    plain.scalarLocalFacts = ZR_NULL;
    for (TZrUInt32 slot = 0u; slot < slotCount; ++slot) {
        for (size_t query = 0u; query < sizeof(kSlotQueries) / sizeof(kSlotQueries[0]); ++query) {
            TZrBool expected = kSlotQueries[query](&plain, slot);
            TEST_ASSERT_EQUAL_INT(expected, kSlotQueries[query](stored, slot));
            positive += expected ? 1u : 0u;
        }
        for (TZrUInt32 index = 0u; index <= stored->function->instructionsLength; ++index) {
            TEST_ASSERT_EQUAL_INT(backend_aot_c_scalar_locals_instruction_writes_primitive(&plain, index, slot),
                                  backend_aot_c_scalar_locals_instruction_writes_primitive(stored, index, slot));
            for (size_t query = 0u; query < sizeof(kWrittenQueries) / sizeof(kWrittenQueries[0]); ++query) {
                TZrBool expected = kWrittenQueries[query](&plain, slot, index);
                TEST_ASSERT_EQUAL_INT(expected, kWrittenQueries[query](stored, slot, index));
                positive += expected ? 1u : 0u;
            }
        }
    }
    return positive;
}

static unsigned compare_source(const char *source) {
    SZrString *name = ZrCore_String_CreateFromNative(g_state, "facts.zr");
    SZrFunction *function = ZrParser_Source_Compile(g_state, source, strlen(source), name);
    SZrAotExecIrModule module;
    unsigned positive = 0u;

    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(backend_aot_exec_ir_build_module(g_state, function, &module));
    TEST_ASSERT_GREATER_THAN_UINT(0u, module.functionCount);
    for (TZrUInt32 index = 0u; index < module.functionCount; ++index) {
        positive += compare_function(&module.functions[index]);
    }
    backend_aot_exec_ir_release_module(g_state, &module);
    ZrCore_Function_ReleaseHostRoot(g_state, function);
    return positive;
}

static void test_branches_and_loops(void) {
    TEST_ASSERT_GREATER_THAN_UINT(0u, compare_source(
            "fn work(limit: int, scale: float): float {\n"
            "    var total: int = 0;\n"
            "    var sum: float = 0.5;\n"
            "    var seen: bool = false;\n"
            "    for (var i: int = 0; i < limit; i = i + 1) {\n"
            "        if (i > 3 && !seen) { total = total + i; seen = true; } else { sum = sum * scale; }\n"
            "    }\n"
            "    if (seen) { return sum + <float> total; }\n"
            "    return sum;\n"
            "}\n"
            "return work(7, 1.5);\n"));
}

/* A converted boolean has the boolean type, but the bool value query does not accept it in a later block. */
static void test_converted_booleans(void) {
    TEST_ASSERT_GREATER_THAN_UINT(0u, compare_source(
            "fn pick(value: int): int {\n"
            "    var flag: bool = <bool> value;\n"
            "    var copy: bool = flag;\n"
            "    if (value > 1) { value = value + 1; }\n"
            "    if (flag) { return value; }\n"
            "    if (copy) { return 2; }\n"
            "    return 0;\n"
            "}\n"
            "return pick(3);\n"));
}

/* Some results in this loop get their type from the SemIR record of the instruction alone. */
static void test_results_typed_by_semir(void) {
    TEST_ASSERT_GREATER_THAN_UINT(0u, compare_source(
            "var state = 23;\n"
            "var checksum = 0;\n"
            "var outer = 0;\n"
            "while (outer <= 5) {\n"
            "    var inner = 0;\n"
            "    while (inner <= 6) {\n"
            "        state = (state * 97 + outer * 13 + inner * 17 + 19) % 65521;\n"
            "        if (state % 11 == 0) {\n"
            "            checksum = checksum + state / 11 + outer;\n"
            "        } else if (state % 3 == 0) {\n"
            "            checksum = checksum + (state ^ (outer + inner)) + 17;\n"
            "        } else {\n"
            "            checksum = checksum + state % 31 + outer + inner;\n"
            "        }\n"
            "        inner = inner + 1;\n"
            "    }\n"
            "    outer = outer + 1;\n"
            "}\n"
            "return checksum;\n"));
}

static void test_captured_and_dynamic_slots(void) {
    TEST_ASSERT_GREATER_THAN_UINT(0u, compare_source(
            "fn outer(seed: int): int {\n"
            "    var count: int = seed;\n"
            "    var values = [1, 2, 3];\n"
            "    var add = fn(step: int): int => count + step;\n"
            "    var other = count;\n"
            "    while (other < 10) { other = other + values[1]; }\n"
            "    return add(other);\n"
            "}\n"
            "return outer(2);\n"));
}

static void test_exception_handlers(void) {
    compare_source(
            "fn guarded(value: int): int {\n"
            "    var kept: int = value;\n"
            "    try { kept = kept + 1; throw \"stop\"; } catch (e) { kept = kept + 2; }\n"
            "    return kept;\n"
            "}\n"
            "return guarded(1);\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_branches_and_loops);
    RUN_TEST(test_converted_booleans);
    RUN_TEST(test_results_typed_by_semir);
    RUN_TEST(test_captured_and_dynamic_slots);
    RUN_TEST(test_exception_handlers);
    return UNITY_END();
}
