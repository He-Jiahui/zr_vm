/* Runs the versions of functions that only use numbers, and checks which functions get one. */
#include "unity.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "harness/path_support.h"
#include "harness/runtime_support.h"
#include "zr_vm_core/debug.h"
#include "zr_vm_core/machine_code.h"
#include "zr_vm_core/string.h"
#include "zr_vm_library/aot_runtime.h"
#include "zr_vm_parser.h"
#include "zr_vm_parser/writer.h"

#define ROOM (256 * 1024)
#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

/* As the module declares it. */
typedef struct {
    TZrInt32 gaveUp;
    TZrInt32 polls;
    SZrState *state;
    ZrAotGeneratedFrame *frame;
} SRun;

typedef TZrInt64 (*FUnary)(SRun *, TZrInt64, TZrInt64);
typedef TZrInt64 (*FBinary)(SRun *, TZrInt64, TZrInt64, TZrInt64);

static const TZrInt64 VALUES[] = {0, 1, -1, 2, -2, 7, -13, 1000003, INT32_MAX, INT32_MIN, (TZrInt64)INT32_MAX + 1,
                                  (TZrInt64)INT32_MIN - 1, 3037000499, 3037000500, -3037000500, INT64_MAX, INT64_MIN,
                                  INT64_MAX - 1, INT64_MIN + 1, INT64_MAX / 2, INT64_MIN / 2};

static SZrState *gState;
static ZrAotGeneratedFrame gFrame;
static SZrMachineExecutable *gImage;
static TZrDebugSignal gSignal;
static TZrUInt32 gPolls;

void setUp(void) {
    gState = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(gState);
    gImage = ZR_NULL;
    gSignal = 0;
    gPolls = 0u;
    memset(&gFrame, 0, sizeof(gFrame));
    gFrame.stepSignal = &gSignal;
}

void tearDown(void) {
    if (gImage != ZR_NULL) ZrCore_MachineExecutable_Free(gImage);
    if (gState != ZR_NULL) ZrTests_Runtime_State_Destroy(gState);
}

static char *write_module(const char *source) {
    TZrChar path[ZR_TESTS_PATH_MAX];
    SZrString *name = ZrCore_String_Create(gState, "scalar.zr", 9u);
    SZrFunction *function = ZrParser_Source_Compile(gState, source, strlen(source), name);
    TZrSize length;
    char *text;

    TEST_ASSERT_NOT_NULL_MESSAGE(function, source);
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("aot_llvm_scalar_function", "module", "one", ".ll", path, sizeof(path)));
    TEST_ASSERT_TRUE(ZrParser_Writer_WriteAotLlvmFile(gState, function, path));
    text = ZrTests_ReadTextFile(path, &length);
    TEST_ASSERT_NOT_NULL(text);
    return text;
}

static void safe_point(SZrState *state, ZrAotGeneratedFrame *frame) {
    TEST_ASSERT_EQUAL_PTR(gState, state);
    TEST_ASSERT_EQUAL_PTR(&gFrame, frame);
    gPolls++;
}

static void unexpected(void) {
    fprintf(stderr, "a scalar function called a runtime helper\n");
    abort();
}

static TZrPtr resolve(const TZrChar *name, TZrPtr userData) {
    ZR_UNUSED_PARAMETER(userData);
    return strcmp(name, "ZrLibrary_AotRuntime_SafePoint") == 0 ? (TZrPtr)safe_point : (TZrPtr)unexpected;
}

static void load(const char *source) {
    static const char INTERNAL[] = "define internal i64 @zr_aot_scalar_fn_";
    char *text = write_module(source);
    SZrMachineTarget host;
    SZrMachineDiagnostic diagnostic = {0};
    SZrMirModule module = {0};
    SZrMachineObject object = {0};

    /* Only exported functions can be looked up in an image. */
    for (char *at = text; (at = strstr(at, INTERNAL)) != NULL; at++) memset(at + strlen("define "), ' ', strlen("internal"));
    TEST_ASSERT_TRUE(ZrCore_MachineTarget_Host(&host));
    TEST_ASSERT_EQUAL_INT_MESSAGE(ZR_MACHINE_OK, ZrCore_MachineIr_ParseText(text, strlen(text), &module, &diagnostic),
                                  diagnostic.message);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ZR_MACHINE_OK, ZrCore_MachineCode_Compile(&module, &host, &object, &diagnostic),
                                  diagnostic.message);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ZR_MACHINE_OK,
                                  ZrCore_MachineExecutable_Load(&object, resolve, ZR_NULL, &gImage, &diagnostic),
                                  diagnostic.message);
    ZrCore_MachineObject_Free(&object);
    ZrCore_MachineIr_Free(&module);
    free(text);
}

static TZrPtr find(TZrUInt32 index) {
    char name[64];
    TZrPtr found;
    snprintf(name, sizeof(name), "zr_aot_scalar_fn_%u", index);
    found = (TZrPtr)ZrCore_MachineExecutable_Find(gImage, name);
    TEST_ASSERT_NOT_NULL_MESSAGE(found, name);
    return found;
}

static SRun start(void) {
    SRun run = {0, 1024, gState, &gFrame};
    return run;
}

static TZrBool add(TZrInt64 a, TZrInt64 b, TZrInt64 *out) {
    if (b > 0 ? a > INT64_MAX - b : a < INT64_MIN - b) return ZR_FALSE;
    *out = a + b;
    return ZR_TRUE;
}

static TZrBool subtract(TZrInt64 a, TZrInt64 b, TZrInt64 *out) {
    if (b > 0 ? a < INT64_MIN + b : a > INT64_MAX + b) return ZR_FALSE;
    *out = a - b;
    return ZR_TRUE;
}

static TZrBool multiply(TZrInt64 a, TZrInt64 b, TZrInt64 *out) {
    if (a != 0 && b != 0) {
        if (a > 0 ? (b > 0 ? a > INT64_MAX / b : b < INT64_MIN / a) : (b > 0 ? a < INT64_MIN / b : b < INT64_MAX / a)) {
            return ZR_FALSE;
        }
    }
    *out = a * b;
    return ZR_TRUE;
}

static TZrBool divide(TZrInt64 a, TZrInt64 b, TZrInt64 *out) {
    if (b == 0 || (a == INT64_MIN && b == -1)) return ZR_FALSE;
    *out = a / b;
    return ZR_TRUE;
}

static TZrBool modulo(TZrInt64 a, TZrInt64 b, TZrInt64 *out) {
    if (b == 0) return ZR_FALSE;
    *out = b == -1 ? 0 : a % b;
    return ZR_TRUE;
}

static void test_arithmetic_is_exact_or_gives_up(void) {
    static const struct {
        const char *name;
        TZrBool (*exact)(TZrInt64, TZrInt64, TZrInt64 *);
    } CASES[] = {{"add", add}, {"subtract", subtract}, {"multiply", multiply}, {"divide", divide}, {"modulo", modulo}};

    load("fn add(a: int, b: int): int { return a + b; }\n"
         "fn subtract(a: int, b: int): int { return a - b; }\n"
         "fn multiply(a: int, b: int): int { return a * b; }\n"
         "fn divide(a: int, b: int): int { return a / b; }\n"
         "fn modulo(a: int, b: int): int { return a % b; }\n"
         "return add(1, 2) + subtract(1, 2) + multiply(1, 2) + divide(1, 2) + modulo(1, 2);\n");
    for (TZrUInt32 which = 0u; which < COUNT(CASES); which++) {
        FBinary native = (FBinary)find(which + 1u);
        for (TZrUInt32 left = 0u; left < COUNT(VALUES); left++) {
            for (TZrUInt32 right = 0u; right < COUNT(VALUES); right++) {
                SRun run = start();
                TZrInt64 a = VALUES[left];
                TZrInt64 b = VALUES[right];
                TZrInt64 expected = 0;
                TZrBool possible = CASES[which].exact(a, b, &expected);
                TZrInt64 result = native(&run, ROOM, a, b);
                char message[128];

                snprintf(message, sizeof(message), "%s(%lld, %lld)", CASES[which].name, (long long)a, (long long)b);
                if (!run.gaveUp) {
                    TEST_ASSERT_TRUE_MESSAGE(possible, message);
                    TEST_ASSERT_EQUAL_INT64_MESSAGE(expected, result, message);
                } else {
                    /* It may also leave an unusual but possible case to the ordinary version. */
                    TEST_ASSERT_TRUE_MESSAGE(!possible || (which >= 3u ? b <= 0 : which == 2u && (a == 0 || a == -1)),
                                             message);
                }
            }
        }
    }
}

static void test_other_operations(void) {
    static const TZrFloat64 FLOATS[] = {0.0, -0.0, 1.5, -2.25, 1e300, NAN, INFINITY};
    FUnary negate;
    FBinary less;
    FBinary mixed;

    load("fn negate(a: int): int { return -a; }\n"
         "fn less(a: float, b: float): bool { return a < b; }\n"
         "fn mixed(a: int, b: float): float { var flag = a > 3; if (!flag) { return b * 2.0; } return <float>a - b; }\n"
         "return negate(1) + <int>(mixed(1, 2.0)) + (less(1.0, 2.0) ? 1 : 0);\n");
    negate = (FUnary)find(1u);
    less = (FBinary)find(2u);
    mixed = (FBinary)find(3u);
    for (TZrUInt32 index = 0u; index < COUNT(VALUES); index++) {
        SRun run = start();
        TZrInt64 result = negate(&run, ROOM, VALUES[index]);
        TEST_ASSERT_EQUAL_INT(VALUES[index] == INT64_MIN, run.gaveUp);
        if (!run.gaveUp) TEST_ASSERT_EQUAL_INT64(-VALUES[index], result);
    }
    for (TZrUInt32 left = 0u; left < COUNT(FLOATS); left++) {
        for (TZrUInt32 right = 0u; right < COUNT(FLOATS); right++) {
            TZrInt64 a;
            TZrInt64 b;
            SRun run = start();
            memcpy(&a, &FLOATS[left], sizeof(a));
            memcpy(&b, &FLOATS[right], sizeof(b));
            TEST_ASSERT_EQUAL_INT64(FLOATS[left] < FLOATS[right] ? 1 : 0, less(&run, ROOM, a, b));
            TEST_ASSERT_EQUAL_INT(0, run.gaveUp);
        }
    }
    for (TZrInt64 a = 2; a < 6; a++) {
        SRun run = start();
        TZrFloat64 b = 1.25;
        TZrFloat64 value;
        TZrInt64 bits;
        memcpy(&bits, &b, sizeof(bits));
        bits = mixed(&run, ROOM, a, bits);
        memcpy(&value, &bits, sizeof(value));
        TEST_ASSERT_TRUE(value == (a > 3 ? (TZrFloat64)a - b : b * 2.0));
    }
}

static void test_recursion_stays_in_its_room(void) {
    FUnary depth;
    SRun run = start();
    TZrInt64 deepest = 0;

    load("fn depth(n: int): int { if (n <= 0) { return 0; } return depth(n - 1) + 1; }\n"
         "return depth(3);\n");
    depth = (FUnary)find(1u);
    TEST_ASSERT_EQUAL_INT64(100, depth(&run, ROOM, 100));
    TEST_ASSERT_EQUAL_INT(0, run.gaveUp);
    while (!run.gaveUp) deepest = depth(&run, ROOM, deepest + 1);
    run = start();
    (void)depth(&run, ROOM, INT64_MAX);
    TEST_ASSERT_EQUAL_INT(1, run.gaveUp);
    run = start();
    (void)depth(&run, 0, 1);
    TEST_ASSERT_EQUAL_INT(1, run.gaveUp);
}

static void test_loops_poll_and_stop_for_a_debugger(void) {
    static const TZrDebugSignal HOOKS[] = {ZR_DEBUG_HOOK_MASK_CALL, ZR_DEBUG_HOOK_MASK_RETURN, ZR_DEBUG_HOOK_MASK_LINE,
                                           ZR_DEBUG_HOOK_MASK_COUNT};
    FUnary count;
    SRun run = start();

    load("fn count(n: int): int { var i = 0; while (i < n) { i = i + 1; } return i; }\n"
         "return count(3);\n");
    count = (FUnary)find(1u);
    TEST_ASSERT_EQUAL_INT64(10240, count(&run, ROOM, 10240));
    TEST_ASSERT_EQUAL_INT(0, run.gaveUp);
    TEST_ASSERT_EQUAL_UINT32(10u, gPolls);
    for (TZrUInt32 index = 0u; index < COUNT(HOOKS); index++) {
        gSignal = HOOKS[index];
        run = start();
        (void)count(&run, ROOM, INT64_MAX);
        TEST_ASSERT_EQUAL_INT(1, run.gaveUp);
    }
}

static void test_which_functions_have_a_scalar_version(void) {
    static const struct {
        const char *source;
        TZrUInt32 expected;
    } CASES[] = {
            {"fn f(a: int): int { return a + 1; } return f(1);", 1u},
            {"fn f(a: int): bool { if (a == 0) { return true; } return g(a - 1); }\n"
             "fn g(a: int): bool { if (a == 0) { return false; } return f(a - 1); } return f(4) ? 1 : 0;", 2u},
            {"fn f(a: string): int { return 1; } return f(\"a\");", 0u},
            {"fn f(a: int): string { return \"a\"; } f(1); return 1;", 0u},
            {"fn f(a: int[]): int { return a[0]; } return f([1]);", 0u},
            {"fn f(a: int): int { try { return 1 / a; } catch (e) { return 0; } } return f(1);", 0u},
            {"fn f(a: int): int { throw \"a\"; } fn g(a: int): int { return f(a) + 1; } return g(1);", 0u},
            {"var total = 0; fn f(a: int): int { total = total + a; return total; } return f(1);", 0u},
            {"fn f(a: int): int { while (true) { a = a + 1; } } fn g(a: int): int { return f(a); }\n"
             "if (g == null) { return g(1); } return 1;", 0u}};

    for (TZrUInt32 index = 0u; index < COUNT(CASES); index++) {
        char *text = write_module(CASES[index].source);
        TZrUInt32 count = 0u;
        for (const char *at = text; (at = strstr(at, "define internal i64 @zr_aot_scalar_fn_")) != NULL; at++) count++;
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(CASES[index].expected, count, CASES[index].source);
        free(text);
    }
}

static void test_pauses_grow(void) {
    ZrAotFunctionState states[2] = {{0}};
    TZrUInt32 expected = 64u;

    gFrame.functionStates = states;
    gFrame.functionCount = 2u;
    for (TZrUInt32 round = 0u; round < 14u; round++) {
        ZrLibrary_AotRuntime_PauseScalarCalls(&gFrame, 1u);
        TEST_ASSERT_EQUAL_UINT32(expected, states[1].scalarCallsToSkip);
        if (expected < 65536u) expected *= 2u;
    }
    ZrLibrary_AotRuntime_PauseScalarCalls(&gFrame, 2u);
    TEST_ASSERT_EQUAL_UINT32(0u, states[0].scalarCallsToSkip);
}

int main(void) {
    SZrMachineTarget host;

    UNITY_BEGIN();
    RUN_TEST(test_which_functions_have_a_scalar_version);
    RUN_TEST(test_pauses_grow);
    if (ZrCore_MachineTarget_Host(&host)) {
        RUN_TEST(test_arithmetic_is_exact_or_gives_up);
        RUN_TEST(test_other_operations);
        RUN_TEST(test_recursion_stays_in_its_room);
        RUN_TEST(test_loops_poll_and_stop_for_a_debugger);
    }
    return UNITY_END();
}
