#include "unity.h"

#include "tests/harness/runtime_support.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_library/aot_runtime.h"

static SZrState *state;

void setUp(void) {
    state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(state);
}

void tearDown(void) {
    ZrTests_Runtime_State_Destroy(state);
}

static void test_aot_dynamic_numeric_comparisons(void) {
    SZrFunction function = {0};
    SZrTypeValueOnStack slots[3] = {0};
    ZrAotGeneratedFrame frame = {0};
    SZrTypeValue *left = ZrCore_Stack_GetValue(slots);
    SZrTypeValue *right = ZrCore_Stack_GetValue(slots + 1);
    SZrTypeValue *result = ZrCore_Stack_GetValue(slots + 2);
    frame.function = &function;
    frame.slotBase = slots;
    frame.generatedFrameSlotCount = 3u;

    ZrCore_Value_InitAsFloat(state, left, 0.0);
    ZrCore_Value_InitAsInt(state, right, 0);
    TEST_ASSERT_FALSE(ZrCore_Value_Equal(state, left, right));
    TEST_ASSERT_TRUE(ZrLibrary_AotRuntime_LogicalEqual(state, &frame, 2, 0, 1));
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_BOOL, result->type);
    TEST_ASSERT_TRUE(result->value.nativeObject.nativeBool);
    TEST_ASSERT_TRUE(ZrLibrary_AotRuntime_LogicalNotEqual(state, &frame, 2, 1, 0));
    TEST_ASSERT_FALSE(result->value.nativeObject.nativeBool);

    ZrCore_Value_InitAsFloat(state, left, -0.5);
    TEST_ASSERT_TRUE(ZrLibrary_AotRuntime_LogicalLessFloat(state, &frame, 2, 0, 1));
    TEST_ASSERT_TRUE(result->value.nativeObject.nativeBool);
    ZrCore_Value_InitAsInt(state, left, 9007199254740993LL);
    ZrCore_Value_InitAsInt(state, right, 9007199254740992LL);
    TEST_ASSERT_TRUE(ZrLibrary_AotRuntime_LogicalGreaterFloat(state, &frame, 2, 0, 1));
    TEST_ASSERT_TRUE(result->value.nativeObject.nativeBool);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_aot_dynamic_numeric_comparisons);
    return UNITY_END();
}
