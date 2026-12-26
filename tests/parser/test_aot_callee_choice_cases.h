/* A generated direct call never looks at the called variable again, so the
 * compiler may name the callee only when every path to the call agrees on it. */

typedef struct SZrTestAotCalleeChoiceCase {
    const char *name;
    const char *source;
    /* Function that contains the calls, and what each of them must resolve to:
     * a function name, or "?" when the call has to read the variable. */
    const char *caller;
    const char *callees;
} SZrTestAotCalleeChoiceCase;

#define CALLEE_CHOICE_FUNCTIONS                          \
    "fn add(a: int, b: int): int { return a + b; }\n"    \
    "fn sub(a: int, b: int): int { return a - b; }\n"

static const char *aot_callee_choice_function_name(const SZrFunction *function) {
    return function != ZR_NULL && function->functionName != ZR_NULL
                   ? ZrCore_String_GetNativeString(function->functionName)
                   : "";
}

static void aot_callee_choice_check(const SZrTestAotCalleeChoiceCase *testCase) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    SZrAotFunctionTable table;
    SZrFunction *root;
    const SZrFunction *caller = ZR_NULL;
    char callees[128] = "";

    TEST_ASSERT_NOT_NULL(state);
    root = compile_source(state, testCase->source, "callee_choice.zr");
    TEST_ASSERT_NOT_NULL_MESSAGE(root, testCase->name);
    memset(&table, 0, sizeof(table));
    TEST_ASSERT_TRUE(backend_aot_build_function_table(state, root, &table));
    for (TZrUInt32 i = 0u; i < table.count; ++i) {
        const SZrFunction *function = table.entries[i].function;
        if (function != root && strcmp(aot_callee_choice_function_name(function), testCase->caller) == 0) {
            caller = function;
        }
    }
    TEST_ASSERT_NOT_NULL_MESSAGE(caller, testCase->name);

    for (TZrUInt32 i = 0u; i < caller->instructionsLength; ++i) {
        const TZrInstruction *instruction = &caller->instructionsList[i];
        const char *callee = "?";
        TZrUInt32 index;
        switch (instruction->instruction.operationCode) {
            case ZR_INSTRUCTION_ENUM(FUNCTION_CALL):
            case ZR_INSTRUCTION_ENUM(FUNCTION_TAIL_CALL):
            case ZR_INSTRUCTION_ENUM(DYN_CALL):
            case ZR_INSTRUCTION_ENUM(DYN_TAIL_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_CALL):
            case ZR_INSTRUCTION_ENUM(KNOWN_VM_TAIL_CALL):
            case ZR_INSTRUCTION_ENUM(SUPER_FUNCTION_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_KNOWN_VM_CALL_NO_ARGS):
            case ZR_INSTRUCTION_ENUM(SUPER_DYN_CALL_NO_ARGS):
                break;
            default:
                continue;
        }
        index = backend_aot_resolve_callable_slot_function_index_before_instruction(
                &table, state, caller, i, instruction->instruction.operand.operand1[0]);
        for (TZrUInt32 entry = 0u; entry < table.count; ++entry) {
            if (table.entries[entry].flatIndex == index) {
                callee = aot_callee_choice_function_name(table.entries[entry].function);
            }
        }
        TEST_ASSERT_TRUE(strlen(callees) + strlen(callee) + 2u < sizeof(callees));
        strcat(callees, callees[0] != '\0' ? " " : "");
        strcat(callees, callee);
    }
    TEST_ASSERT_EQUAL_STRING_MESSAGE(testCase->callees, callees, testCase->name);

    backend_aot_release_function_table(state, &table);
    ZrCore_Function_Free(state, root);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_aot_callee_is_named_only_when_every_path_agrees(void) {
    static const SZrTestAotCalleeChoiceCase CASES[] = {
            {"one function", CALLEE_CHOICE_FUNCTIONS
             "fn go(n: int): int { var f = add; var r = 0;\n"
             "  for (var i = 0; i < n; i = i + 1) { r = r + f(i, 1); } return r; }\n"
             "return go(3);\n",
             "go", "add"},
            {"same function on both paths", CALLEE_CHOICE_FUNCTIONS
             "fn go(c: bool): int { var f = sub; if (c) { f = add; } else { f = add; } return f(1, 2); }\n"
             "return go(true);\n",
             "go", "add"},
            {"one path assigns", CALLEE_CHOICE_FUNCTIONS
             "fn go(c: bool): int { var f = add; if (c) { f = sub; } return f(1, 2); }\n"
             "return go(true);\n",
             "go", "?"},
            {"assigned later in a loop", CALLEE_CHOICE_FUNCTIONS
             "fn go(n: int): int { var f = add; var r = 0;\n"
             "  for (var i = 0; i < n; i = i + 1) { r = r + f(i, 1); f = sub; } return r; }\n"
             "return go(3);\n",
             "go", "?"},
            {"parameter", CALLEE_CHOICE_FUNCTIONS
             "fn go(f: fn(int, int) -> int, c: bool): int { if (c) { f = sub; } return f(1, 2); }\n"
             "return go(add, true);\n",
             "go", "?"},
            {"assigned in a try block", CALLEE_CHOICE_FUNCTIONS
             "fn go(c: int): int { var f = add; var r = 0;\n"
             "  try { r = 10 / c; f = sub; r = 10 / (c - 1); } catch (e) { return f(1, 2); } return f(3, 4); }\n"
             "return go(1);\n",
             "go", "? sub"},
            {"captured and never changed", CALLEE_CHOICE_FUNCTIONS
             "fn go(): int { return add(1, 2) + sub(3, 4); }\n"
             "return go();\n",
             "go", "add sub"},
            {"a capture count is not a slot",
             "fn go(): int {\n"
             "  fn a(): int { return 1; } fn b(): int { return a(); }\n"
             "  fn c(): int { return a() + b(); } fn d(): int { return a() + b() + c(); }\n"
             "  return a() + b() + c() + d(); }\n"
             "return go();\n",
             "go", "a b c d"},
            {"captured and reassigned", CALLEE_CHOICE_FUNCTIONS
             "var f = add;\n"
             "fn go(): int { return f(1, 2); }\n"
             "var first = go();\n"
             "f = sub;\n"
             "return first + go();\n",
             "go", "?"},
            {"captured after a conditional assignment", CALLEE_CHOICE_FUNCTIONS
             "fn outer(c: bool): int { var f = add; if (c) { f = sub; }\n"
             "  fn go(): int { return f(1, 2); }\n"
             "  return go(); }\n"
             "return outer(true);\n",
             "go", "?"},
            {"called before it exists",
             "fn go(n: int): int { return late(n); }\n"
             "var first = 0; try { first = go(1); } catch (e) { first = 2; }\n"
             "fn late(n: int): int { return n; }\n"
             "return first + go(1);\n",
             "go", "?"},
            {"exists before anything runs",
             "var start = 3;\n"
             "fn go(n: int): int { return late(n) + add(n, 1); }\n"
             "fn late(n: int): int { return n + start; }\n" CALLEE_CHOICE_FUNCTIONS
             "return go(1);\n",
             "go", "late add"},
    };
    for (TZrSize i = 0u; i < sizeof(CASES) / sizeof(CASES[0]); ++i) aot_callee_choice_check(&CASES[i]);
}
