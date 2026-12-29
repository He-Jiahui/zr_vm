#include <stdio.h>
#include <string.h>

#include "command/command.h"

#define CLI_ASSERT_TRUE(condition, message)                                                                            \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            fprintf(stderr, "assertion failed: %s\n", message);                                                        \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)

#define CLI_ASSERT_INT_EQ(expected, actual, message)                                                                   \
    do {                                                                                                               \
        if ((expected) != (actual)) {                                                                                  \
            fprintf(stderr,                                                                                             \
                    "assertion failed: %s (expected=%d actual=%d)\n",                                                 \
                    message,                                                                                            \
                    (int)(expected),                                                                                    \
                    (int)(actual));                                                                                     \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)

#define CLI_ASSERT_SIZE_EQ(expected, actual, message)                                                                  \
    do {                                                                                                               \
        if ((expected) != (actual)) {                                                                                  \
            fprintf(stderr,                                                                                             \
                    "assertion failed: %s (expected=%llu actual=%llu)\n",                                             \
                    message,                                                                                            \
                    (unsigned long long)(expected),                                                                     \
                    (unsigned long long)(actual));                                                                      \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)

#define CLI_ASSERT_STR_EQ(expected, actual, message)                                                                   \
    do {                                                                                                               \
        const char *expectedValue__ = (expected);                                                                      \
        const char *actualValue__ = (actual);                                                                          \
        if (expectedValue__ == ZR_NULL || actualValue__ == ZR_NULL || strcmp(expectedValue__, actualValue__) != 0) {  \
            fprintf(stderr,                                                                                             \
                    "assertion failed: %s (expected=%s actual=%s)\n",                                                 \
                    message,                                                                                            \
                    expectedValue__ != ZR_NULL ? expectedValue__ : "<null>",                                           \
                    actualValue__ != ZR_NULL ? actualValue__ : "<null>");                                              \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)

/* 集中检查解析失败的错误文字，使互斥选项测试同时约束可诊断性。 */
static int cli_assert_parse_failure_contains(int argc,
                                             char **argv,
                                             const char *expectedFragment,
                                             const char *message) {
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(argc, argv, &command, error, sizeof(error)), message);
    CLI_ASSERT_TRUE(strstr(error, expectedFragment) != ZR_NULL, "parse error should contain expected fragment");
    return 0;
}

/* 确认 -- 之后的参数保持原始顺序，并交由运行路径而非 CLI 选项解析器消费。 */
static int cli_assert_program_args(const SZrCliCommand *command,
                                   TZrSize expectedCount,
                                   const char *const *expectedArgs) {
    TZrSize index;

    CLI_ASSERT_TRUE(command != ZR_NULL, "command should not be null");
    CLI_ASSERT_SIZE_EQ(expectedCount, command->programArgCount, "program arg count should match");
    if (expectedCount == 0) {
        CLI_ASSERT_TRUE(command->programArgs == ZR_NULL, "program args should be null when empty");
        return 0;
    }

    CLI_ASSERT_TRUE(command->programArgs != ZR_NULL, "program args should be present");
    for (index = 0; index < expectedCount; index++) {
        CLI_ASSERT_STR_EQ(expectedArgs[index], command->programArgs[index], "program arg should match");
    }

    return 0;
}

/* 覆盖 explain optimize 独立子命令的过滤选项，避免被通用运行参数语法抢先消费。 */
static int test_explain_optimize_mode_parse(void) {
    char *argv[] = {
        "zr_vm_cli", "explain", "optimize", "--json", "--reason", "bounds",
        "--backend", "aot", "--limit", "2"
    };
    char *missingSubcommand[] = {"zr_vm_cli", "explain"};
    char *mixedMode[] = {"zr_vm_cli", "explain", "optimize", "--run"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(
                        (int)(sizeof(argv) / sizeof(argv[0])), argv,
                        &command, error, sizeof(error)),
                    "explain optimize should parse");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_EXPLAIN_OPTIMIZE, command.mode,
                      "mode should be explain optimize");
    CLI_ASSERT_TRUE(command.explainOptimize.json == ZR_TRUE,
                    "explain optimize should preserve json flag");
    CLI_ASSERT_TRUE(command.explainOptimize.reasonMask ==
                        ZR_OPTIMIZATION_REMARK_REASON_MASK(
                            ZR_OPTIMIZATION_REMARK_REASON_BOUNDS),
                    "explain optimize should parse reason filter");
    CLI_ASSERT_TRUE(command.explainOptimize.backendMask ==
                        ZR_OPTIMIZATION_REMARK_BACKEND_AOT,
                    "explain optimize should parse backend filter");
    CLI_ASSERT_TRUE(command.explainOptimize.pageLimit == 2u,
                    "explain optimize should parse page limit");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(
                        (int)(sizeof(missingSubcommand) / sizeof(missingSubcommand[0])),
                        missingSubcommand, &command, error, sizeof(error)),
                    "explain without optimize should fail");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(
                        (int)(sizeof(mixedMode) / sizeof(mixedMode[0])), mixedMode,
                        &command, error, sizeof(error)),
                    "explain optimize should reject runtime modifiers");
    return 0;
}

/* 无用户参数时应进入交互模式，这是 CLI 默认入口契约。 */
static int test_no_args_enters_repl(void) {
    char *argv[] = {"zr_vm_cli"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(1, argv, &command, error, sizeof(error)), "parse no-args");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_REPL, command.mode, "mode should be repl");
    CLI_ASSERT_TRUE(command.projectPath == ZR_NULL, "repl should not have project path");
    return 0;
}

/* 位置项目路径仍映射到项目运行模式，防止新增子命令破坏旧调用方式。 */
static int test_positional_project_keeps_run_compatibility(void) {
    char *argv[] = {"zr_vm_cli", "demo.zrp"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(2, argv, &command, error, sizeof(error)), "parse positional run");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT, command.mode, "mode should be run project");
    CLI_ASSERT_TRUE(command.projectPath != ZR_NULL, "project path should be present");
    CLI_ASSERT_TRUE(strcmp(command.projectPath, "demo.zrp") == 0, "project path should match positional arg");
    CLI_ASSERT_TRUE(command.inlineCode == ZR_NULL, "positional run should not have inline code");
    CLI_ASSERT_TRUE(command.moduleName == ZR_NULL, "positional run should not have module override");
    CLI_ASSERT_TRUE(!command.interactiveAfterRun, "positional run should not enable interactive follow-up by default");
    return 0;
}

/* 帮助别名是终止模式，不能与需要执行的主模式叠加。 */
static int test_help_aliases_and_exclusivity(void) {
    char *argv1[] = {"zr_vm_cli", "--help"};
    char *argv2[] = {"zr_vm_cli", "-h"};
    char *argv3[] = {"zr_vm_cli", "-?"};
    char *argv4[] = {"zr_vm_cli", "-h", "demo.zrp"};
    char *topic[] = {"zr", "help", "check"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(3, topic, &command, error, sizeof(error)), "parse help check");
    CLI_ASSERT_STR_EQ("check", command.helpVerb, "specific help topic");
    CLI_ASSERT_TRUE(ZrCli_Command_Parse(2, argv1, &command, error, sizeof(error)), "parse --help");
    CLI_ASSERT_TRUE(command.helpVerb == ZR_NULL, "general help must clear the previous topic");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_HELP, command.mode, "mode should be help");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(2, argv2, &command, error, sizeof(error)), "parse -h");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_HELP, command.mode, "mode should be help");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(2, argv3, &command, error, sizeof(error)), "parse -?");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_HELP, command.mode, "mode should be help");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv4, &command, error, sizeof(error)),
                    "help combined with run target should fail");
    CLI_ASSERT_TRUE(strstr(error, "cannot be combined") != ZR_NULL, "help exclusivity should be enforced");
    return 0;
}

/* 版本别名是终止模式，不能与项目或内联执行混用。 */
static int test_version_aliases_and_exclusivity(void) {
    char *argv1[] = {"zr_vm_cli", "--version"};
    char *argv2[] = {"zr_vm_cli", "-V"};
    char *argv3[] = {"zr_vm_cli", "--version", "-i"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(2, argv1, &command, error, sizeof(error)), "parse --version");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_VERSION, command.mode, "mode should be version");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(2, argv2, &command, error, sizeof(error)), "parse -V");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_VERSION, command.mode, "mode should be version");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv3, &command, error, sizeof(error)),
                    "version combined with interactive should fail");
    CLI_ASSERT_TRUE(strstr(error, "cannot be combined") != ZR_NULL, "version exclusivity should be enforced");
    return 0;
}

/* 内联代码入口应把源码交给运行模式，而非误识别为项目路径。 */
static int test_inline_code_aliases_parse(void) {
    char *argv1[] = {"zr_vm_cli", "-e", "return 1;"};
    char *argv2[] = {"zr_vm_cli", "-c", "return 2;"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(3, argv1, &command, error, sizeof(error)), "parse -e code");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_INLINE, command.mode, "mode should be inline");
    CLI_ASSERT_STR_EQ("return 1;", command.inlineCode, "inline code should match -e");
    CLI_ASSERT_TRUE(command.projectPath == ZR_NULL, "inline code should not set project path");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(3, argv2, &command, error, sizeof(error)), "parse -c code");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_INLINE, command.mode, "mode should be inline");
    CLI_ASSERT_STR_EQ("return 2;", command.inlineCode, "inline code should match -c");
    return 0;
}

/* 显式模块名需与项目路径共同解析，供运行时选择非默认入口模块。 */
static int test_project_module_mode_parse(void) {
    char *argv[] = {"zr_vm_cli", "--project", "demo.zrp", "-m", "tools.seed", "--execution-mode", "binary"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(7, argv, &command, error, sizeof(error)), "parse project module mode");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT_MODULE, command.mode, "mode should be run project module");
    CLI_ASSERT_STR_EQ("demo.zrp", command.projectPath, "project path should match");
    CLI_ASSERT_STR_EQ("tools.seed", command.moduleName, "module name should match");
    CLI_ASSERT_INT_EQ(ZR_CLI_EXECUTION_MODE_BINARY, command.executionMode, "execution mode should match");
    return 0;
}

/* 模块运行缺少项目或混用互斥模式时必须在执行前拒绝。 */
static int test_module_mode_requires_project_and_rejects_unsupported_combinations(void) {
    char *argv1[] = {"zr_vm_cli", "-m", "tools.seed"};
    char *argv2[] = {"zr_vm_cli", "--compile", "demo.zrp", "-m", "tools.seed"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv1, &command, error, sizeof(error)),
                    "-m without --project should fail");
    CLI_ASSERT_TRUE(strstr(error, "--project") != ZR_NULL, "module mode error should mention --project");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, argv2, &command, error, sizeof(error)),
                    "-m with --compile should fail");
    CLI_ASSERT_TRUE(strstr(error, "--compile") != ZR_NULL, "compile+module error should mention compile");
    return 0;
}

/* 交互尾随模式只允许附着到可运行命令，防止无执行结果时启动 REPL。 */
static int test_interactive_modifier_parse_and_validate(void) {
    char *argv1[] = {"zr_vm_cli", "-i"};
    char *argv2[] = {"zr_vm_cli", "demo.zrp", "-i"};
    char *argv3[] = {"zr_vm_cli", "--compile", "demo.zrp", "-i"};
    char *argv4[] = {"zr_vm_cli", "--help", "-i"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(2, argv1, &command, error, sizeof(error)), "parse repl interactive alias");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_REPL, command.mode, "interactive-only should map to repl");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(3, argv2, &command, error, sizeof(error)), "parse run + interactive");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT, command.mode, "mode should be run project");
    CLI_ASSERT_TRUE(command.interactiveAfterRun, "interactive follow-up should be enabled");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, argv3, &command, error, sizeof(error)),
                    "compile-only interactive should fail");
    CLI_ASSERT_TRUE(strstr(error, "--interactive") != ZR_NULL, "compile-only interactive error should mention interactive");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv4, &command, error, sizeof(error)),
                    "help + interactive should fail");
    CLI_ASSERT_TRUE(strstr(error, "cannot be combined") != ZR_NULL, "interactive help error should mention combine");
    return 0;
}

/* --tui 只附着 REPL 或 --interactive 尾随会话，避免无交互路径误进全屏界面。 */
static int test_tui_modifier_parse_and_validate(void) {
    char *argv1[] = {"zr_vm_cli", "--tui"};
    char *argv2[] = {"zr_vm_cli", "repl", "--tui"};
    char *argv3[] = {"zr_vm_cli", "demo.zrp", "-i", "--tui"};
    char *argv4[] = {"zr_vm_cli", "demo.zrp", "--tui"};
    char *argv5[] = {"zr_vm_cli", "--help", "--tui"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(2, argv1, &command, error, sizeof(error)), "parse bare --tui");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_REPL, command.mode, "--tui should enter repl");
    CLI_ASSERT_TRUE(command.preferTui, "--tui should request the terminal UI");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(3, argv2, &command, error, sizeof(error)), "parse zr repl --tui");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_REPL, command.mode, "repl --tui should stay in repl");
    CLI_ASSERT_TRUE(command.preferTui, "repl --tui should request the terminal UI");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(4, argv3, &command, error, sizeof(error)), "parse run + interactive + tui");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT, command.mode, "mode should stay run project");
    CLI_ASSERT_TRUE(command.interactiveAfterRun, "interactive follow-up should stay enabled");
    CLI_ASSERT_TRUE(command.preferTui, "interactive follow-up should keep the tui request");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv4, &command, error, sizeof(error)),
                    "run without interactive should reject --tui");
    CLI_ASSERT_TRUE(strstr(error, "--tui") != ZR_NULL, "tui run error should mention --tui");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv5, &command, error, sizeof(error)), "help + tui should fail");
    CLI_ASSERT_TRUE(strstr(error, "cannot be combined") != ZR_NULL, "tui help error should mention combine");
    return 0;
}

/* 带值选项缺参必须被解析层拒绝，不能把后续选项错当其值。 */
static int test_missing_required_values_fail(void) {
    char *argv1[] = {"zr_vm_cli", "--compile"};
    char *argv2[] = {"zr_vm_cli", "--project"};
    char *argv3[] = {"zr_vm_cli", "--project", "demo.zrp", "-m"};
    char *argv4[] = {"zr_vm_cli", "-e"};
    char *argv5[] = {"zr_vm_cli", "--debug", "--debug-address"};
    char *argv6[] = {"zr_vm_cli", "demo.zrp", "--execution-mode"};
    char *argv7[] = {"zr_vm_cli", "demo.zrp", "--execution-mode", "aot_c"};

    if (cli_assert_parse_failure_contains(2, argv1, "Missing <project.zrp> after --compile", "compile without path should fail") != 0) {
        return 1;
    }
    if (cli_assert_parse_failure_contains(2, argv2, "Missing <project.zrp> after --project", "project without path should fail") != 0) {
        return 1;
    }
    if (cli_assert_parse_failure_contains(4, argv3, "Missing <module> after -m", "module flag without module should fail") != 0) {
        return 1;
    }
    if (cli_assert_parse_failure_contains(2, argv4, "Missing inline code after -e", "inline -e without code should fail") != 0) {
        return 1;
    }
    if (cli_assert_parse_failure_contains(3, argv5, "Missing address after --debug-address", "debug-address without value should fail") != 0) {
        return 1;
    }
    if (cli_assert_parse_failure_contains(3, argv6, "Missing execution mode after --execution-mode", "execution-mode without value should fail") != 0) {
        return 1;
    }
    if (cli_assert_parse_failure_contains(4, argv7, "Unknown execution mode: aot_c", "removed aot execution mode should fail") != 0) {
        return 1;
    }
    return 0;
}

/* 分隔符之后是被运行程序的参数，必须停止 CLI 自身的选项识别。 */
static int test_passthrough_arguments_stop_cli_parsing(void) {
    char *argv1[] = {"zr_vm_cli", "demo.zrp", "--execution-mode", "binary", "--", "arg1", "--debug", "-x"};
    char *argv2[] = {"zr_vm_cli", "--compile", "demo.zrp", "--run", "--", "seed", "42"};
    const char *expected1[] = {"arg1", "--debug", "-x"};
    const char *expected2[] = {"seed", "42"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(8, argv1, &command, error, sizeof(error)), "parse run with passthrough");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT, command.mode, "mode should be run project");
    CLI_ASSERT_INT_EQ(ZR_CLI_EXECUTION_MODE_BINARY, command.executionMode, "execution mode should stay binary");
    if (cli_assert_program_args(&command, 3, expected1) != 0) {
        return 1;
    }

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(7, argv2, &command, error, sizeof(error)), "parse compile run with passthrough");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_COMPILE_PROJECT, command.mode, "mode should be compile project");
    CLI_ASSERT_TRUE(command.runAfterCompile, "compile run should stay enabled");
    if (cli_assert_program_args(&command, 2, expected2) != 0) {
        return 1;
    }
    return 0;
}

/* 内联和模块运行路径均须保留分隔符后的程序参数。 */
static int test_inline_and_module_passthrough_parse(void) {
    char *argv1[] = {"zr_vm_cli", "-e", "return 1;", "-i", "--", "foo", "bar"};
    char *argv2[] = {"zr_vm_cli", "--project", "demo.zrp", "-m", "tools.seed", "--", "seed"};
    const char *expected1[] = {"foo", "bar"};
    const char *expected2[] = {"seed"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(7, argv1, &command, error, sizeof(error)),
                    "inline with passthrough and interactive should parse");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_INLINE, command.mode, "mode should be inline");
    CLI_ASSERT_STR_EQ("-e", command.inlineModeAlias, "inline alias should be preserved");
    CLI_ASSERT_TRUE(command.interactiveAfterRun, "inline interactive tail should be enabled");
    if (cli_assert_program_args(&command, 2, expected1) != 0) {
        return 1;
    }

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(7, argv2, &command, error, sizeof(error)),
                    "project module with passthrough should parse");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT_MODULE, command.mode, "mode should be project module");
    CLI_ASSERT_INT_EQ(ZR_CLI_EXECUTION_MODE_INTERP, command.executionMode, "module mode should default to interp");
    if (cli_assert_program_args(&command, 1, expected2) != 0) {
        return 1;
    }
    return 0;
}

/* 仅执行路径允许接收程序参数，终止型命令不应静默吞入。 */
static int test_passthrough_arguments_require_active_run_path(void) {
    char *argv1[] = {"zr_vm_cli", "--compile", "demo.zrp", "--", "arg1"};
    char *argv2[] = {"zr_vm_cli", "--", "arg1"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, argv1, &command, error, sizeof(error)),
                    "compile-only passthrough should fail");
    CLI_ASSERT_TRUE(strstr(error, "active run path") != ZR_NULL, "compile-only passthrough error should mention run path");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv2, &command, error, sizeof(error)),
                    "repl passthrough should fail");
    CLI_ASSERT_TRUE(strstr(error, "run path") != ZR_NULL, "repl passthrough error should mention run path");
    return 0;
}

/* 内联求值与项目编译、调试及模块入口的选项边界应明确拒绝。 */
static int test_eval_rejects_compile_debug_and_module_options(void) {
    char *argv1[] = {"zr_vm_cli", "-e", "return 1;", "--debug"};
    char *argv2[] = {"zr_vm_cli", "-c", "return 1;", "--compile", "demo.zrp"};
    char *argv3[] = {"zr_vm_cli", "-e", "return 1;", "-m", "tools.seed"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, argv1, &command, error, sizeof(error)),
                    "eval + debug should fail");
    CLI_ASSERT_TRUE(strstr(error, "-e") != ZR_NULL || strstr(error, "-c") != ZR_NULL,
                    "eval debug error should mention inline mode");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, argv2, &command, error, sizeof(error)),
                    "eval + compile should fail");
    CLI_ASSERT_TRUE(strstr(error, "--compile") != ZR_NULL, "eval compile error should mention compile");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, argv3, &command, error, sizeof(error)),
                    "eval + module should fail");
    CLI_ASSERT_TRUE(strstr(error, "-m") != ZR_NULL, "eval module error should mention -m");
    return 0;
}

/* 覆盖项目编译及产物选项组合，确保模式字段供编译器正确消费。 */
static int test_compile_flag_combinations_parse(void) {
    char *argv[] = {"zr_vm_cli",
                    "--compile",
                    "demo.zrp",
                    "--intermediate",
                    "--incremental",
                    "--emit-zrm",
                    "--emit-aot-c",
                    "--run"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(8, argv, &command, error, sizeof(error)), "parse compile flags");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_COMPILE_PROJECT, command.mode, "mode should be compile project");
    CLI_ASSERT_TRUE(strcmp(command.projectPath, "demo.zrp") == 0, "compile path should match");
    CLI_ASSERT_TRUE(command.emitIntermediate, "intermediate flag should be set");
    CLI_ASSERT_TRUE(command.incremental, "incremental flag should be set");
    CLI_ASSERT_TRUE(command.emitZrm, "emit-zrm flag should be set");
    CLI_ASSERT_TRUE(command.emitAotC, "emit-aot-c flag should be set");
    CLI_ASSERT_TRUE(command.runAfterCompile, "run flag should be set");
    CLI_ASSERT_INT_EQ(ZR_CLI_EXECUTION_MODE_BINARY, command.executionMode, "compile run should default to binary");
    CLI_ASSERT_TRUE(!command.interactiveAfterRun, "interactive tail should stay disabled by default");
    return 0;
}

static int test_native_aot_flags_parse(void) {
    char *both[] = {"zr_vm_cli", "--compile", "demo.zrp", "--emit-aot-object", "--emit-aot-llvm",
                    "--aot-target", "x86_64-pc-windows-msvc"};
    char *host[] = {"zr_vm_cli", "build", "demo.zrp", "--emit-aot-object"};
    char *noCompile[] = {"zr_vm_cli", "demo.zrp", "--emit-aot-object"};
    char *noOutput[] = {"zr_vm_cli", "--compile", "demo.zrp", "--aot-target", "x86_64-apple-darwin"};
    char *noTriple[] = {"zr_vm_cli", "--compile", "demo.zrp", "--emit-aot-llvm", "--aot-target"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(7, both, &command, error, sizeof(error)), "native AOT flags should parse");
    CLI_ASSERT_TRUE(command.emitAotObject && command.emitAotLlvm && !command.emitAotC, "each flag sets its own output");
    CLI_ASSERT_TRUE(command.aotTargetTriple != ZR_NULL &&
                            strcmp(command.aotTargetTriple, "x86_64-pc-windows-msvc") == 0,
                    "target triple should be kept");
    CLI_ASSERT_TRUE(ZrCli_Command_Parse(4, host, &command, error, sizeof(error)), "zr build should accept object output");
    CLI_ASSERT_TRUE(command.emitAotObject && command.aotTargetTriple == ZR_NULL, "the host is the default target");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, noCompile, &command, error, sizeof(error)), "object output needs compile");
    CLI_ASSERT_TRUE(strstr(error, "--compile") != ZR_NULL, "error should mention compile");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, noOutput, &command, error, sizeof(error)), "a target needs an output");
    CLI_ASSERT_TRUE(strstr(error, "--emit-aot-object") != ZR_NULL, "error should mention the outputs");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, noTriple, &command, error, sizeof(error)), "a missing triple should fail");
    CLI_ASSERT_TRUE(strstr(error, "<triple>") != ZR_NULL, "error should mention the triple");
    return 0;
}

/* 编译后运行再进入交互的串联模式需保持三个动作的解析状态。 */
static int test_compile_run_interactive_parse(void) {
    char *argv[] = {"zr_vm_cli", "--compile", "demo.zrp", "--run", "-i"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(5, argv, &command, error, sizeof(error)),
                    "compile run interactive should parse");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_COMPILE_PROJECT, command.mode, "mode should be compile project");
    CLI_ASSERT_TRUE(command.runAfterCompile, "run should stay enabled");
    CLI_ASSERT_TRUE(command.interactiveAfterRun, "interactive tail should be enabled");
    CLI_ASSERT_INT_EQ(ZR_CLI_EXECUTION_MODE_BINARY, command.executionMode, "compile run interactive should default to binary");
    return 0;
}

/* 只供编译使用的选项不能在纯运行路径静默生效。 */
static int test_compile_only_modifiers_require_compile(void) {
    char *argv1[] = {"zr_vm_cli", "--run"};
    char *argv2[] = {"zr_vm_cli", "--intermediate"};
    char *argv3[] = {"zr_vm_cli", "--incremental"};
    char *argv4[] = {"zr_vm_cli", "--emit-zrm"};
    char *argv5[] = {"zr_vm_cli", "--emit-aot-c"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(2, argv1, &command, error, sizeof(error)), "--run without compile should fail");
    CLI_ASSERT_TRUE(strstr(error, "--compile") != ZR_NULL, "run error should mention compile");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(2, argv2, &command, error, sizeof(error)),
                    "--intermediate without compile should fail");
    CLI_ASSERT_TRUE(strstr(error, "--compile") != ZR_NULL, "intermediate error should mention compile");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(2, argv3, &command, error, sizeof(error)),
                    "--incremental without compile should fail");
    CLI_ASSERT_TRUE(strstr(error, "--compile") != ZR_NULL, "incremental error should mention compile");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(2, argv4, &command, error, sizeof(error)),
                    "--emit-zrm without compile should fail");
    CLI_ASSERT_TRUE(strstr(error, "--compile") != ZR_NULL, "emit-zrm error should mention compile");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(2, argv5, &command, error, sizeof(error)),
                    "--emit-aot-c without compile should fail");
    CLI_ASSERT_TRUE(strstr(error, "--compile") != ZR_NULL, "emit-aot-c error should mention compile");
    return 0;
}

/* 运行期参数必须绑定实际运行路径，不能附着到只编译命令。 */
static int test_run_only_runtime_options_require_active_run_path(void) {
    char *argv1[] = {"zr_vm_cli", "demo.zrp", "--execution-mode", "binary", "--emit-executed-via"};
    char *argv2[] = {"zr_vm_cli", "--compile", "demo.zrp", "--emit-executed-via"};
    char *argv3[] = {"zr_vm_cli", "--compile", "demo.zrp", "--execution-mode", "binary"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(5, argv1, &command, error, sizeof(error)),
                    "emit executed_via should be accepted on binary run");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT, command.mode, "mode should stay run project");
    CLI_ASSERT_INT_EQ(ZR_CLI_EXECUTION_MODE_BINARY, command.executionMode, "run execution mode should stay binary");
    CLI_ASSERT_TRUE(command.emitExecutedVia, "emit executed_via flag should be set");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, argv2, &command, error, sizeof(error)),
                    "--emit-executed-via without an active run path should fail");
    CLI_ASSERT_TRUE(strstr(error, "active run path") != ZR_NULL,
                    "emit executed_via compile-only error should mention active run path");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, argv3, &command, error, sizeof(error)),
                    "--execution-mode without compile --run should fail");
    CLI_ASSERT_TRUE(strstr(error, "active run path") != ZR_NULL,
                    "execution mode compile-only error should mention active run path");
    return 0;
}

/* 调试地址、等待和端点输出选项应保留给运行期调试启动。 */
static int test_debug_run_flags_parse(void) {
    char *argv1[] = {"zr_vm_cli",
                     "demo.zrp",
                     "--debug",
                     "--debug-address",
                     "127.0.0.1:4711",
                     "--debug-wait",
                     "--debug-print-endpoint"};
    char *argv2[] = {"zr_vm_cli", "--compile", "demo.zrp", "--run", "--debug"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(7, argv1, &command, error, sizeof(error)), "parse run debug flags");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT, command.mode, "mode should be run project");
    CLI_ASSERT_TRUE(command.debugEnabled, "debug flag should be set");
    CLI_ASSERT_TRUE(command.debugAddress != ZR_NULL, "debug address should be present");
    CLI_ASSERT_TRUE(strcmp(command.debugAddress, "127.0.0.1:4711") == 0, "debug address should match");
    CLI_ASSERT_TRUE(command.debugWait, "debug wait should be set");
    CLI_ASSERT_TRUE(command.debugPrintEndpoint, "debug print endpoint should be set");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(5, argv2, &command, error, sizeof(error)),
                    "parse compile run debug flags");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_COMPILE_PROJECT, command.mode, "mode should be compile project");
    CLI_ASSERT_TRUE(command.runAfterCompile, "run flag should be set");
    CLI_ASSERT_TRUE(command.debugEnabled, "compile run debug flag should be set");
    CLI_ASSERT_INT_EQ(ZR_CLI_EXECUTION_MODE_BINARY, command.executionMode, "compile run should default to binary");
    return 0;
}

/* 调试修饰项必须依附调试运行，防止产生无调试器的虚假配置。 */
static int test_debug_flags_require_debug_and_active_run_path(void) {
    char *argv1[] = {"zr_vm_cli", "demo.zrp", "--debug-address", "127.0.0.1:9000"};
    char *argv2[] = {"zr_vm_cli", "demo.zrp", "--debug-wait"};
    char *argv3[] = {"zr_vm_cli", "demo.zrp", "--debug-print-endpoint"};
    char *argv4[] = {"zr_vm_cli", "--debug"};
    char *argv5[] = {"zr_vm_cli", "--compile", "demo.zrp", "--debug"};
    char *argv6[] = {"zr_vm_cli", "demo.zrp", "--debug-address"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, argv1, &command, error, sizeof(error)),
                    "--debug-address without --debug should fail");
    CLI_ASSERT_TRUE(strstr(error, "--debug") != ZR_NULL, "debug address error should mention debug");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv2, &command, error, sizeof(error)),
                    "--debug-wait without --debug should fail");
    CLI_ASSERT_TRUE(strstr(error, "--debug") != ZR_NULL, "debug wait error should mention debug");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv3, &command, error, sizeof(error)),
                    "--debug-print-endpoint without --debug should fail");
    CLI_ASSERT_TRUE(strstr(error, "--debug") != ZR_NULL, "debug print endpoint error should mention debug");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(2, argv4, &command, error, sizeof(error)), "--debug without run path should fail");
    CLI_ASSERT_TRUE(strstr(error, "run path") != ZR_NULL, "debug without run path error should mention run path");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, argv5, &command, error, sizeof(error)),
                    "--debug on compile-only path should fail");
    CLI_ASSERT_TRUE(strstr(error, "active run path") != ZR_NULL,
                    "compile-only debug error should mention active run path");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv6, &command, error, sizeof(error)),
                    "--debug-address without value should fail");
    CLI_ASSERT_TRUE(strstr(error, "Missing") != ZR_NULL, "missing debug address should mention missing");
    return 0;
}

/* 性能采样参数可进入运行路径，但当前不支持与调试钩子并用。 */
static int test_profile_run_flags_parse_and_reject_debug_combo(void) {
    char *argv1[] = {"zr_vm_cli", "demo.zrp", "--profile=profile.txt"};
    char *argv2[] = {"zr_vm_cli", "--compile", "demo.zrp", "--run", "--profile"};
    char *argv3[] = {"zr_vm_cli", "demo.zrp", "--profile", "--debug"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(3, argv1, &command, error, sizeof(error)), "parse run profile flag");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT, command.mode, "mode should be run project");
    CLI_ASSERT_TRUE(command.profileEnabled, "profile flag should be set");
    CLI_ASSERT_STR_EQ("profile.txt", command.profileOutputPath, "profile output path should match");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(5, argv2, &command, error, sizeof(error)),
                    "parse compile run profile flag");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_COMPILE_PROJECT, command.mode, "mode should be compile project");
    CLI_ASSERT_TRUE(command.runAfterCompile, "run flag should be set");
    CLI_ASSERT_TRUE(command.profileEnabled, "compile run profile flag should be set");
    CLI_ASSERT_TRUE(command.profileOutputPath == ZR_NULL, "bare --profile should use stdout");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, argv3, &command, error, sizeof(error)),
                    "profile plus debug should fail");
    CLI_ASSERT_TRUE(strstr(error, "--profile") != ZR_NULL && strstr(error, "--debug") != ZR_NULL,
                    "profile debug conflict should mention both flags");
    return 0;
}

/* 覆盖率输出与其他执行钩子的互斥关系必须在 CLI 解析期确定。 */
static int test_coverage_run_flags_parse_and_reject_hook_conflicts(void) {
    char *argv1[] = {"zr_vm_cli", "demo.zrp", "--coverage=coverage.txt"};
    char *argv2[] = {"zr_vm_cli", "--compile", "demo.zrp", "--run", "--coverage"};
    char *argv3[] = {"zr_vm_cli", "demo.zrp", "--coverage", "--debug"};
    char *argv4[] = {"zr_vm_cli", "demo.zrp", "--coverage", "--profile"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(3, argv1, &command, error, sizeof(error)), "parse run coverage flag");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT, command.mode, "mode should be run project");
    CLI_ASSERT_TRUE(command.coverageEnabled, "coverage flag should be set");
    CLI_ASSERT_STR_EQ("coverage.txt", command.coverageOutputPath, "coverage output path should match");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(5, argv2, &command, error, sizeof(error)),
                    "parse compile run coverage flag");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_COMPILE_PROJECT, command.mode, "mode should be compile project");
    CLI_ASSERT_TRUE(command.runAfterCompile, "run flag should be set");
    CLI_ASSERT_TRUE(command.coverageEnabled, "compile run coverage flag should be set");
    CLI_ASSERT_TRUE(command.coverageOutputPath == ZR_NULL, "bare --coverage should use stdout");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, argv3, &command, error, sizeof(error)),
                    "coverage plus debug should fail");
    CLI_ASSERT_TRUE(strstr(error, "--coverage") != ZR_NULL && strstr(error, "--debug") != ZR_NULL,
                    "coverage debug conflict should mention both flags");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, argv4, &command, error, sizeof(error)),
                    "coverage plus profile should fail");
    CLI_ASSERT_TRUE(strstr(error, "--coverage") != ZR_NULL && strstr(error, "--profile") != ZR_NULL,
                    "coverage profile conflict should mention both flags");
    return 0;
}

/* 字节码导出依赖有效输出路径，空路径应在运行前被拒绝。 */
static int test_dump_bytecode_run_flags_parse_and_require_output_path(void) {
    char *argv1[] = {"zr_vm_cli", "demo.zrp", "--dump-bytecode", "bytecode.txt"};
    char *argv2[] = {"zr_vm_cli", "--compile", "demo.zrp", "--run", "--dump-bytecode", "bytecode.txt"};
    char *argv3[] = {"zr_vm_cli", "demo.zrp", "--dump-bytecode"};
    char *argv4[] = {"zr_vm_cli", "--compile", "demo.zrp", "--dump-bytecode", "bytecode.txt"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(4, argv1, &command, error, sizeof(error)), "parse run dump bytecode flag");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT, command.mode, "mode should be run project");
    CLI_ASSERT_TRUE(command.dumpBytecodeEnabled, "dump bytecode flag should be set");
    CLI_ASSERT_STR_EQ("bytecode.txt", command.dumpBytecodeOutputPath, "dump bytecode output path should match");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(6, argv2, &command, error, sizeof(error)),
                    "parse compile run dump bytecode flag");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_COMPILE_PROJECT, command.mode, "mode should be compile project");
    CLI_ASSERT_TRUE(command.runAfterCompile, "run flag should be set");
    CLI_ASSERT_TRUE(command.dumpBytecodeEnabled, "compile run dump bytecode flag should be set");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv3, &command, error, sizeof(error)),
                    "dump bytecode without output path should fail");
    CLI_ASSERT_TRUE(strstr(error, "Missing output path") != ZR_NULL,
                    "dump bytecode missing path error should mention missing output path");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, argv4, &command, error, sizeof(error)),
                    "compile-only dump bytecode should fail");
    CLI_ASSERT_TRUE(strstr(error, "active run path") != ZR_NULL,
                    "compile-only dump bytecode error should mention active run path");
    return 0;
}

/* 堆摘要只对实际运行有意义，不能附着到终止型或纯编译模式。 */
static int test_heap_summary_run_flags_parse_and_require_run_path(void) {
    char *argv1[] = {"zr_vm_cli", "demo.zrp", "--heap-summary"};
    char *argv2[] = {"zr_vm_cli", "--compile", "demo.zrp", "--run", "--heap-summary=heap.txt"};
    char *argv3[] = {"zr_vm_cli", "--compile", "demo.zrp", "--heap-summary"};
    char *argv4[] = {"zr_vm_cli", "--heap-summary="};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(3, argv1, &command, error, sizeof(error)), "parse run heap summary flag");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_RUN_PROJECT, command.mode, "mode should be run project");
    CLI_ASSERT_TRUE(command.heapSummaryEnabled, "heap summary flag should be set");
    CLI_ASSERT_TRUE(command.heapSummaryOutputPath == ZR_NULL, "bare --heap-summary should use stdout");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(5, argv2, &command, error, sizeof(error)),
                    "parse compile run heap summary flag");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_COMPILE_PROJECT, command.mode, "mode should be compile project");
    CLI_ASSERT_TRUE(command.runAfterCompile, "run flag should be set");
    CLI_ASSERT_TRUE(command.heapSummaryEnabled, "compile run heap summary flag should be set");
    CLI_ASSERT_STR_EQ("heap.txt", command.heapSummaryOutputPath, "heap summary output path should match");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, argv3, &command, error, sizeof(error)),
                    "compile-only heap summary should fail");
    CLI_ASSERT_TRUE(strstr(error, "--heap-summary") != ZR_NULL,
                    "compile-only heap summary error should mention heap summary");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(2, argv4, &command, error, sizeof(error)),
                    "heap summary with empty output path should fail");
    CLI_ASSERT_TRUE(strstr(error, "Missing output path") != ZR_NULL,
                    "empty heap summary path error should mention missing output path");
    return 0;
}

/* 元数据摘要子命令的文件路径应路由至独立检查模式。 */
static int test_zrp_metadata_dump_mode_parse(void) {
    char *argv[] = {"zr_vm_cli", "--dump-zrp-metadata", "module.zrp"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(3, argv, &command, error, sizeof(error)),
                    "parse zrp metadata dump mode");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_DUMP_ZRP_METADATA,
                      command.mode,
                      "mode should be zrp metadata dump");
    CLI_ASSERT_STR_EQ("module.zrp", command.zrpMetadataPath, "zrp metadata path should match");
    CLI_ASSERT_TRUE(command.projectPath == ZR_NULL, "dump mode should not set project path");
    return 0;
}

/* 元数据差异命令必须保留前后两个文件路径及顺序。 */
static int test_zrp_metadata_diff_mode_parse(void) {
    char *argv[] = {"zr_vm_cli", "--diff-zrp-metadata", "before.zrp", "after.zrp"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(4, argv, &command, error, sizeof(error)),
                    "parse zrp metadata diff mode");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_DIFF_ZRP_METADATA,
                      command.mode,
                      "mode should be zrp metadata diff");
    CLI_ASSERT_STR_EQ("before.zrp", command.zrpMetadataBeforePath, "zrp metadata before path should match");
    CLI_ASSERT_STR_EQ("after.zrp", command.zrpMetadataAfterPath, "zrp metadata after path should match");
    CLI_ASSERT_TRUE(command.projectPath == ZR_NULL, "diff mode should not set project path");
    CLI_ASSERT_TRUE(command.zrpMetadataPath == ZR_NULL, "diff mode should not set dump path");
    return 0;
}

/* 版本检查应进入只读元数据入口并持有所检文件路径。 */
static int test_zrp_metadata_version_check_mode_parse(void) {
    char *argv[] = {"zr_vm_cli", "--check-zrp-metadata-version", "module.zrp"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(3, argv, &command, error, sizeof(error)),
                    "parse zrp metadata version check mode");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_CHECK_ZRP_METADATA_VERSION,
                      command.mode,
                      "mode should be zrp metadata version check");
    CLI_ASSERT_STR_EQ("module.zrp",
                      command.zrpMetadataVersionCheckPath,
                      "zrp metadata version check path should match");
    CLI_ASSERT_TRUE(command.projectPath == ZR_NULL, "version check mode should not set project path");
    CLI_ASSERT_TRUE(command.zrpMetadataPath == ZR_NULL, "version check mode should not set dump path");
    CLI_ASSERT_TRUE(command.zrpMetadataBeforePath == ZR_NULL, "version check mode should not set diff before path");
    CLI_ASSERT_TRUE(command.zrpMetadataAfterPath == ZR_NULL, "version check mode should not set diff after path");
    return 0;
}

/* 迁移子命令的 check/write、格式和生成文件开关需交给迁移入口。 */
static int test_syntax_migration_mode_parse(void) {
    char *checkArgv[] = {"zr_vm_cli", "migrate", "syntax", "legacy.zr", "--check", "--format", "json"};
    char *writeArgv[] = {"zr_vm_cli", "migrate", "syntax", "legacy.zr", "--write", "--format=text",
                         "--include-generated", "--language-from", "legacy", "--language-to", "current"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(7, checkArgv, &command, error, sizeof(error)),
                    "parse syntax migration check mode");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_MIGRATE_SYNTAX, command.mode, "mode should be syntax migration");
    CLI_ASSERT_STR_EQ("legacy.zr", command.migrationPath, "migration path should match");
    CLI_ASSERT_TRUE(command.migrationCheck, "check should be set");
    CLI_ASSERT_TRUE(!command.migrationWrite, "check should not write");
    CLI_ASSERT_INT_EQ(ZR_CLI_MIGRATION_FORMAT_JSON, command.migrationFormat, "format should be json");

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(11, writeArgv, &command, error, sizeof(error)),
                    "parse syntax migration write mode");
    CLI_ASSERT_TRUE(command.migrationWrite, "write should be set");
    CLI_ASSERT_TRUE(!command.migrationCheck, "write should not check");
    CLI_ASSERT_TRUE(command.migrationIncludeGenerated, "generated opt-in should be retained");
    CLI_ASSERT_INT_EQ(ZR_CLI_MIGRATION_FORMAT_TEXT, command.migrationFormat, "format should be text");
    return 0;
}

/* test 子命令的过滤、并发和超时参数应路由到测试运行器。 */
static int test_test_mode_parse(void) {
    char *argv[] = {
            "zr_vm_cli", "test", "demo.zrp", "--filter", "suite::*",
            "--jobs", "4", "--timeout", "1500ms", "--list"
    };
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(10, argv, &command, error, sizeof(error)),
                    "parse test mode");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_TEST, command.mode, "mode should be test");
    CLI_ASSERT_STR_EQ("demo.zrp", command.testPath, "test path should match");
    CLI_ASSERT_STR_EQ("suite::*", command.testFilter, "test filter should match");
    CLI_ASSERT_INT_EQ(4, command.testJobs, "test jobs should match");
    CLI_ASSERT_TRUE(command.testTimeoutMilliseconds == 1500U,
                    "test timeout should be normalized to milliseconds");
    CLI_ASSERT_TRUE(command.testList, "test list flag should be retained");
    return 0;
}

/* test 子命令必须拒绝缺值、重复和非法范围参数。 */
static int test_test_mode_rejects_invalid_options(void) {
    char *missingTarget[] = {"zr_vm_cli", "test"};
    char *zeroJobs[] = {"zr_vm_cli", "test", "demo.zrp", "--jobs", "0"};
    char *badTimeout[] = {"zr_vm_cli", "test", "demo.zrp", "--timeout", "5"};
    char *duplicateJobs[] = {
            "zr_vm_cli", "test", "demo.zrp", "--jobs", "1", "--jobs", "2"
    };
    char *duplicateTimeout[] = {
            "zr_vm_cli", "test", "demo.zrp", "--timeout", "1s", "--timeout", "2s"
    };
    char *runtimeModifier[] = {"zr_vm_cli", "test", "demo.zrp", "--debug"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(ZrCli_Command_Parse(2, missingTarget, &command, error, sizeof(error)),
                    "test should accept the current directory by default");
    CLI_ASSERT_INT_EQ(ZR_CLI_MODE_TEST, command.mode, "test should select test mode");
    CLI_ASSERT_STR_EQ(".", command.testPath, "test should default to the current directory");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, zeroJobs, &command, error, sizeof(error)),
                    "test should reject zero jobs");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, badTimeout, &command, error, sizeof(error)),
                    "test timeout should require an explicit unit");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(7, duplicateJobs, &command, error, sizeof(error)),
                    "test should reject duplicate jobs");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(7, duplicateTimeout, &command, error, sizeof(error)),
                    "test should reject duplicate timeout");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, runtimeModifier, &command, error, sizeof(error)),
                    "test should reject runtime modifiers");
    return 0;
}

/* 迁移模式应拒绝与一般项目运行选项组合，避免意外执行。 */
static int test_syntax_migration_mode_rejects_invalid_combinations(void) {
    char *missingSyntax[] = {"zr_vm_cli", "migrate", "legacy.zr", "--check"};
    char *missingPath[] = {"zr_vm_cli", "migrate", "syntax", "--check"};
    char *missingOperation[] = {"zr_vm_cli", "migrate", "syntax", "legacy.zr"};
    char *conflictingOperation[] = {"zr_vm_cli", "migrate", "syntax", "legacy.zr", "--check", "--write"};
    char *invalidFormat[] = {"zr_vm_cli", "migrate", "syntax", "legacy.zr", "--check", "--format", "yaml"};
    char *invalidDirection[] = {"zr_vm_cli", "migrate", "syntax", "legacy.zr", "--check", "--language-from", "current"};
    char *runtimeModifier[] = {"zr_vm_cli", "migrate", "syntax", "legacy.zr", "--check", "--run"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, missingSyntax, &command, error, sizeof(error)),
                    "migration subcommand should require syntax");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, missingPath, &command, error, sizeof(error)),
                    "migration should require a path");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, missingOperation, &command, error, sizeof(error)),
                    "migration should require check or write");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(6, conflictingOperation, &command, error, sizeof(error)),
                    "migration check and write should conflict");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(7, invalidFormat, &command, error, sizeof(error)),
                    "migration should reject unsupported format");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(7, invalidDirection, &command, error, sizeof(error)),
                    "migration should reject unsupported source language");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(6, runtimeModifier, &command, error, sizeof(error)),
                    "migration should reject runtime modifiers");
    return 0;
}

/* 未知选项及重复主模式必须失败，防止静默选择错误执行路径。 */
static int test_unknown_and_duplicate_modes_fail(void) {
    char *argv1[] = {"zr_vm_cli", "--wat"};
    char *argv2[] = {"zr_vm_cli", "--compile", "a.zrp", "--compile", "b.zrp"};
    char *argv3[] = {"zr_vm_cli", "a.zrp", "b.zrp"};
    char *argv4[] = {"zr_vm_cli", "-e", "return 1;", "-c", "return 2;"};
    char *argv5[] = {"zr_vm_cli", "--dump-zrp-metadata"};
    char *argv6[] = {"zr_vm_cli", "--diff-zrp-metadata", "before.zrp"};
    char *argv7[] = {"zr_vm_cli", "--diff-zrp-metadata", "before.zrp", "after.zrp", "-i"};
    char *argv8[] = {"zr_vm_cli", "--check-zrp-metadata-version"};
    char *argv9[] = {"zr_vm_cli", "--check-zrp-metadata-version", "module.zrp", "--heap-summary"};
    char error[256];
    SZrCliCommand command;

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(2, argv1, &command, error, sizeof(error)), "unknown flag should fail");
    CLI_ASSERT_TRUE(strstr(error, "Unknown option") != ZR_NULL, "unknown flag message should mention unknown option");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, argv2, &command, error, sizeof(error)), "duplicate compile should fail");
    CLI_ASSERT_TRUE(strstr(error, "Duplicate") != ZR_NULL, "duplicate compile message should mention duplicate");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv3, &command, error, sizeof(error)),
                    "multiple positional args should fail");
    CLI_ASSERT_TRUE(strstr(error, "Unexpected positional") != ZR_NULL,
                    "multiple positional args message should mention unexpected positional");

    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, argv4, &command, error, sizeof(error)),
                    "multiple inline modes should fail");
    CLI_ASSERT_TRUE(strstr(error, "Duplicate") != ZR_NULL || strstr(error, "cannot be combined") != ZR_NULL,
                    "duplicate inline mode should mention conflict");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(2, argv5, &command, error, sizeof(error)),
                    "dump mode without path should fail");
    CLI_ASSERT_TRUE(strstr(error, "Missing <file> after --dump-zrp-metadata") != ZR_NULL,
                    "dump mode missing path should mention option");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(3, argv6, &command, error, sizeof(error)),
                    "diff mode without after path should fail");
    CLI_ASSERT_TRUE(strstr(error, "Missing <after> after --diff-zrp-metadata <before>") != ZR_NULL,
                    "diff mode missing after path should mention option");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(5, argv7, &command, error, sizeof(error)),
                    "diff mode with modifiers should fail");
    CLI_ASSERT_TRUE(strstr(error, "--diff-zrp-metadata cannot be combined") != ZR_NULL,
                    "diff mode should reject modifiers");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(2, argv8, &command, error, sizeof(error)),
                    "version check mode without path should fail");
    CLI_ASSERT_TRUE(strstr(error, "Missing <file> after --check-zrp-metadata-version") != ZR_NULL,
                    "version check mode missing path should mention option");
    CLI_ASSERT_TRUE(!ZrCli_Command_Parse(4, argv9, &command, error, sizeof(error)),
                    "version check mode with modifiers should fail");
    CLI_ASSERT_TRUE(strstr(error, "--check-zrp-metadata-version cannot be combined") != ZR_NULL,
                    "version check mode should reject modifiers");
    return 0;
}

int main(void) {
    if (test_no_args_enters_repl() != 0) {
        return 1;
    }
    if (test_positional_project_keeps_run_compatibility() != 0) {
        return 1;
    }
    if (test_help_aliases_and_exclusivity() != 0) {
        return 1;
    }
    if (test_version_aliases_and_exclusivity() != 0) {
        return 1;
    }
    if (test_inline_code_aliases_parse() != 0) {
        return 1;
    }
    if (test_project_module_mode_parse() != 0) {
        return 1;
    }
    if (test_module_mode_requires_project_and_rejects_unsupported_combinations() != 0) {
        return 1;
    }
    if (test_interactive_modifier_parse_and_validate() != 0) {
        return 1;
    }
    if (test_tui_modifier_parse_and_validate() != 0) {
        return 1;
    }
    if (test_missing_required_values_fail() != 0) {
        return 1;
    }
    if (test_passthrough_arguments_stop_cli_parsing() != 0) {
        return 1;
    }
    if (test_inline_and_module_passthrough_parse() != 0) {
        return 1;
    }
    if (test_passthrough_arguments_require_active_run_path() != 0) {
        return 1;
    }
    if (test_eval_rejects_compile_debug_and_module_options() != 0) {
        return 1;
    }
    if (test_compile_flag_combinations_parse() != 0) {
        return 1;
    }
    if (test_native_aot_flags_parse() != 0) {
        return 1;
    }
    if (test_compile_run_interactive_parse() != 0) {
        return 1;
    }
    if (test_compile_only_modifiers_require_compile() != 0) {
        return 1;
    }
    if (test_run_only_runtime_options_require_active_run_path() != 0) {
        return 1;
    }
    if (test_debug_run_flags_parse() != 0) {
        return 1;
    }
    if (test_debug_flags_require_debug_and_active_run_path() != 0) {
        return 1;
    }
    if (test_profile_run_flags_parse_and_reject_debug_combo() != 0) {
        return 1;
    }
    if (test_coverage_run_flags_parse_and_reject_hook_conflicts() != 0) {
        return 1;
    }
    if (test_dump_bytecode_run_flags_parse_and_require_output_path() != 0) {
        return 1;
    }
    if (test_heap_summary_run_flags_parse_and_require_run_path() != 0) {
        return 1;
    }
    if (test_zrp_metadata_dump_mode_parse() != 0) {
        return 1;
    }
    if (test_zrp_metadata_diff_mode_parse() != 0) {
        return 1;
    }
    if (test_zrp_metadata_version_check_mode_parse() != 0) {
        return 1;
    }
    if (test_syntax_migration_mode_parse() != 0) {
        return 1;
    }
    if (test_test_mode_parse() != 0) {
        return 1;
    }
    if (test_test_mode_rejects_invalid_options() != 0) {
        return 1;
    }
    if (test_syntax_migration_mode_rejects_invalid_combinations() != 0) {
        return 1;
    }
    if (test_unknown_and_duplicate_modes_fail() != 0) {
        return 1;
    }
    if (test_explain_optimize_mode_parse() != 0) {
        return 1;
    }

    printf("cli args tests passed\n");
    return 0;
}
