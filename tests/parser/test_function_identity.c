/* Two function objects are the same definition only when every identifying field agrees. */
#include "unity.h"
#include "runtime_support.h"
#include "zr_vm_core/function_identity.h"
#include "zr_vm_parser/compiler.h"

#include <string.h>

static SZrState *g_state;
static SZrFunction *g_root;
static const SZrFunction *g_function;
static TZrInstruction g_instructions[256];

void setUp(void) {
    static const char *const source =
            "fn first(value: int): int { return value + 41; }\n"
            "fn second(value: int): int { return value + 42; }\n"
            "return first(1) + second(2);\n";

    g_state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(g_state);
    g_root = ZrParser_Source_Compile(
            g_state, source, strlen(source), ZrCore_String_CreateFromNative(g_state, "identity.zr"));
    TEST_ASSERT_NOT_NULL(g_root);
    TEST_ASSERT_EQUAL_UINT(2u, g_root->childFunctionLength);
    g_function = &g_root->childFunctionList[0];
    TEST_ASSERT_GREATER_THAN_UINT(0u, g_function->instructionsLength);
    TEST_ASSERT_LESS_OR_EQUAL_UINT(256u, g_function->instructionsLength);
}

void tearDown(void) {
    ZrCore_Function_ReleaseHostRoot(g_state, g_root);
    ZrTests_Runtime_State_Destroy(g_state);
}

static TZrBool same(const SZrFunction *other) {
    TZrBool result = ZrCore_Function_HasSameDefinition(g_function, other);
    TEST_ASSERT_EQUAL_INT(result, ZrCore_Function_HasSameDefinition(other, g_function));
    return result;
}

static SZrFunction copy_with_own_instructions(void) {
    SZrFunction copy = *g_function;
    memcpy(g_instructions, g_function->instructionsList, copy.instructionsLength * sizeof(g_instructions[0]));
    copy.instructionsList = g_instructions;
    return copy;
}

static void test_copies_are_the_same_definition(void) {
    SZrFunction shared = *g_function;
    SZrFunction copy = copy_with_own_instructions();

    TEST_ASSERT_TRUE(same(g_function));
    TEST_ASSERT_TRUE(same(&shared));
    TEST_ASSERT_TRUE(same(&copy));
    TEST_ASSERT_FALSE(same(ZR_NULL));
    TEST_ASSERT_FALSE(same(&g_root->childFunctionList[1]));
}

static void test_each_field_counts(void) {
    SZrFunction copy = *g_function;
    copy.instructionsLength--;
    TEST_ASSERT_FALSE(same(&copy));
    copy = *g_function;
    copy.parameterCount++;
    TEST_ASSERT_FALSE(same(&copy));
    copy = *g_function;
    copy.lineInSourceStart++;
    TEST_ASSERT_FALSE(same(&copy));
    copy = *g_function;
    copy.lineInSourceEnd++;
    TEST_ASSERT_FALSE(same(&copy));
    copy = *g_function;
    copy.functionName = ZrCore_String_CreateFromNative(g_state, "other");
    TEST_ASSERT_FALSE(same(&copy));
    copy = *g_function;
    copy.sourceCodeList = ZrCore_String_CreateFromNative(g_state, "other.zr");
    TEST_ASSERT_FALSE(same(&copy));
    copy = *g_function;
    copy.sourceHash = ZrCore_String_CreateFromNative(g_state, "other hash");
    TEST_ASSERT_FALSE(same(&copy));
}

static void test_instructions_and_constants_count(void) {
    SZrFunction copy = copy_with_own_instructions();
    g_instructions[copy.instructionsLength - 1u].instruction.operandExtra ^= 1u;
    TEST_ASSERT_FALSE(same(&copy));
    copy = copy_with_own_instructions();
    copy.constantValueLength++;
    TEST_ASSERT_FALSE(same(&copy));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_copies_are_the_same_definition);
    RUN_TEST(test_each_field_counts);
    RUN_TEST(test_instructions_and_constants_count);
    return UNITY_END();
}
