#include "command/command.h"
#include "command/command_numbers_internal.h"

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "zr_vm_common/zr_version_info.h"
#include "zr_vm_core/log.h"
#include "commands/explain_optimize_command.h"

/* 解析期哨兵：先判断主模式是否互斥，完成全部修饰符校验后才映射公开 mode。 */
typedef enum EZrCliPrimaryMode {
    ZR_CLI_PRIMARY_MODE_NONE = 0,
    ZR_CLI_PRIMARY_MODE_HELP = 1,
    ZR_CLI_PRIMARY_MODE_VERSION = 2,
    ZR_CLI_PRIMARY_MODE_POSITIONAL_PROJECT = 3,
    ZR_CLI_PRIMARY_MODE_COMPILE = 4,
    ZR_CLI_PRIMARY_MODE_INLINE = 5,
    ZR_CLI_PRIMARY_MODE_PROJECT = 6,
    ZR_CLI_PRIMARY_MODE_DUMP_ZRP_METADATA = 7,
    ZR_CLI_PRIMARY_MODE_DIFF_ZRP_METADATA = 8,
    ZR_CLI_PRIMARY_MODE_CHECK_ZRP_METADATA_VERSION = 9,
    ZR_CLI_PRIMARY_MODE_MIGRATE_SYNTAX = 10,
    ZR_CLI_PRIMARY_MODE_TEST = 11,
    ZR_CLI_PRIMARY_MODE_EXPLAIN_OPTIMIZE = 12,
    ZR_CLI_PRIMARY_MODE_LINT = 13
} EZrCliPrimaryMode;

static void zr_cli_write_error(TZrChar *buffer, TZrSize bufferSize, const TZrChar *format, ...) {
    va_list args;

    if (buffer == ZR_NULL || bufferSize == 0 || format == ZR_NULL) {
        return;
    }

    va_start(args, format);
    vsnprintf(buffer, bufferSize, format, args);
    va_end(args);
    buffer[bufferSize - 1] = '\0';
}

/* 所有路径共享同一输出对象；完整重置可避免上一条命令的修饰符泄漏到本次分派。 */
static void zr_cli_command_init(SZrCliCommand *command) {
    if (command == ZR_NULL) {
        return;
    }

    *command = (SZrCliCommand){0};
    command->mode = ZR_CLI_MODE_REPL;
    command->executionMode = ZR_CLI_EXECUTION_MODE_INTERP;
    command->projectPath = ZR_NULL;
    command->inlineCode = ZR_NULL;
    command->inlineModeAlias = ZR_NULL;
    command->moduleName = ZR_NULL;
    command->zrpMetadataPath = ZR_NULL;
    command->zrpMetadataBeforePath = ZR_NULL;
    command->zrpMetadataAfterPath = ZR_NULL;
    command->zrpMetadataVersionCheckPath = ZR_NULL;
    command->migrationPath = ZR_NULL;
    command->testPath = ZR_NULL;
    command->testFilter = ZR_NULL;
    command->programArgs = ZR_NULL;
    command->programArgCount = 0;
    command->testJobs = 1U;
    command->testTimeoutMilliseconds = 0U;
    command->debugAddress = ZR_NULL;
    command->profileOutputPath = ZR_NULL;
    command->coverageOutputPath = ZR_NULL;
    command->dumpBytecodeOutputPath = ZR_NULL;
    command->heapSummaryOutputPath = ZR_NULL;
    command->runAfterCompile = ZR_FALSE;
    command->interactiveAfterRun = ZR_FALSE;
    command->preferTui = ZR_FALSE;
    command->emitIntermediate = ZR_FALSE;
    command->emitZrm = ZR_FALSE;
    command->emitAotC = ZR_FALSE;
    command->emitAotObject = ZR_FALSE;
    command->emitAotLlvm = ZR_FALSE;
    command->aotTargetTriple = ZR_NULL;
    command->incremental = ZR_FALSE;
    command->requireStrictNoGc = ZR_FALSE;
    command->emitExecutedVia = ZR_FALSE;
    command->debugEnabled = ZR_FALSE;
    command->debugWait = ZR_FALSE;
    command->debugPrintEndpoint = ZR_FALSE;
    command->profileEnabled = ZR_FALSE;
    command->coverageEnabled = ZR_FALSE;
    command->dumpBytecodeEnabled = ZR_FALSE;
    command->heapSummaryEnabled = ZR_FALSE;
    command->migrationCheck = ZR_FALSE;
    command->migrationWrite = ZR_FALSE;
    command->migrationIncludeGenerated = ZR_FALSE;
    command->testList = ZR_FALSE;
    command->migrationFormat = ZR_CLI_MIGRATION_FORMAT_JSON;
    ZrCli_ExplainOptimizeOptions_Init(&command->explainOptimize);
}

static TZrBool zr_cli_command_parse_execution_mode(const TZrChar *text, EZrCliExecutionMode *outMode) {
    if (text == ZR_NULL || outMode == ZR_NULL) {
        return ZR_FALSE;
    }

    if (strcmp(text, "interp") == 0) {
        *outMode = ZR_CLI_EXECUTION_MODE_INTERP;
        return ZR_TRUE;
    }
    if (strcmp(text, "binary") == 0) {
        *outMode = ZR_CLI_EXECUTION_MODE_BINARY;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

/* 将 help/version/项目/工具子命令保持互斥，避免 app 收到含混的混合命令。 */
static TZrBool zr_cli_command_set_primary_mode(EZrCliPrimaryMode *currentMode,
                                               EZrCliPrimaryMode nextMode,
                                               const TZrChar *optionLabel,
                                               TZrChar *errorBuffer,
                                               TZrSize errorBufferSize) {
    if (currentMode == ZR_NULL || optionLabel == ZR_NULL) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "Internal CLI parser error.");
        return ZR_FALSE;
    }

    if (*currentMode == ZR_CLI_PRIMARY_MODE_NONE) {
        *currentMode = nextMode;
        return ZR_TRUE;
    }

    if (*currentMode == nextMode) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "Duplicate mode option: %s", optionLabel);
        return ZR_FALSE;
    }

    zr_cli_write_error(errorBuffer, errorBufferSize, "%s cannot be combined with other main modes", optionLabel);
    return ZR_FALSE;
}

static TZrBool zr_cli_command_is_help_alias(const TZrChar *argument) {
    return (TZrBool)(argument != ZR_NULL &&
                     (strcmp(argument, "--help") == 0 || strcmp(argument, "-h") == 0 || strcmp(argument, "-?") == 0));
}

static TZrBool zr_cli_command_is_version_alias(const TZrChar *argument) {
    return (TZrBool)(argument != ZR_NULL &&
                     (strcmp(argument, "--version") == 0 || strcmp(argument, "-V") == 0));
}

static TZrChar *zr_cli_command_format_help_text(const TZrChar *programName) {
    const TZrChar *name = programName != ZR_NULL ? programName : "zr_vm_cli";
    int requiredLength;
    TZrChar *buffer;

    requiredLength = snprintf(
            ZR_NULL,
            0,
            "Usage:\n"
            "  %s\n"
            "  %s <project.zrp> [run-options] [-- <args...>]\n"
            "  %s --compile <project.zrp> [compile-options] [--run [run-options]] [-- <args...>]\n"
            "  %s lint <project.zrp>\n"
            "  %s --dump-zrp-metadata <file>\n"
            "  %s --diff-zrp-metadata <before> <after>\n"
            "  %s --check-zrp-metadata-version <file>\n"
            "  %s migrate syntax <path> (--check|--write) [--format json|text]\n"
            "  %s explain optimize [filters]\n"
            "  zr test <project-or-module> [--filter <pattern>] [--jobs N] [--timeout <duration>] [--list]\n"
            "  %s -e <code> [-- <args...>]\n"
            "  %s -c <code> [-- <args...>]\n"
            "  %s --project <project.zrp> -m <module> [run-options] [-- <args...>]\n"
            "  %s -h | --help | -?\n"
            "  %s -V | --version\n"
            "\n"
            "Main Modes:\n"
            "  no arguments                      Start the REPL.\n"
            "  <project.zrp>                    Run the project entry from the .zrp file.\n"
            "  --compile <project.zrp>          Compile reachable project-local modules.\n"
            "  lint, --lint <project.zrp>       Check StrictNoGC source without writing or running a build.\n"
            "  --dump-zrp-metadata <file>       Print zrp metadata section bytes and counts.\n"
            "  --diff-zrp-metadata <a> <b>      Print zrp metadata section byte/count deltas.\n"
            "  --check-zrp-metadata-version <f> Check the zrp metadata header version and shape.\n"
            "  migrate syntax <path>             Report or safely apply current-parser migration edits.\n"
            "  explain optimize                  Show canonical optimization remarks (use --json for JSON).\n"
            "  -e <code>, -c <code>             Execute inline source with a bare global runtime.\n"
            "  --project <project.zrp> -m <m>   Run a specific module entry inside the project.\n"
            "\n"
            "Modifiers:\n"
            "  -i, --interactive                Run the selected mode, then enter a fresh REPL.\n"
            "  --tui                            Start the REPL in the full-screen terminal UI.\n"
            "  --jit off|quick|tiered           Request background native compilation (default off).\n"
            "  --jit-stats                      Report native execution counts on stderr.\n"
            "  --execution-mode <mode>          Select interp or binary for active run paths.\n"
            "  --emit-executed-via              Print executed_via=<mode> after a successful run.\n"
            "  --debug                          Start the project under the ZR debugger agent.\n"
            "  --debug-address <addr>           Bind the debugger agent to the given host:port.\n"
            "  --debug-wait                     Wait for the debugger client before running user code.\n"
            "  --debug-print-endpoint           Print the resolved debugger endpoint after startup.\n"
            "  --profile[=out]                  Collect deterministic and sampling profiling data.\n"
            "  --coverage[=out]                 Collect executable line coverage data.\n"
            "  --dump-bytecode <out>            Write bytecode disassembly for the loaded entry function.\n"
            "  --heap-summary[=out]             Print or write heap and GC summary after a successful run.\n"
            "  --intermediate                   Also emit .zri files next to .zro outputs.\n"
            "  --emit-zrm                       Pack reachable .zro outputs and resources into a .zrm assembly.\n"
            "  --emit-aot-c                     Emit AOT C sources under the project binary directory.\n"
            "  --emit-aot-object                Emit native object files under aot_native/src; no C or LLVM tool runs.\n"
            "  --emit-aot-llvm                  Emit LLVM IR text under aot_llvm/src.\n"
            "  --aot-target <triple>            Target of the two options above; the default is the host.\n"
            "  --incremental                    Use manifest-based incremental compilation.\n"
            "  --require-strict-no-gc           Require StrictNoGC in the project manifest.\n"
            "  --run                            Run the compiled project after a successful compile.\n"
            "\n"
            "Passthrough:\n"
            "  Use -- to stop CLI parsing. Everything after -- is injected into zr.system.process.arguments.\n"
            "  The injected array starts with an entry identifier, then your passthrough arguments.\n"
            "\n"
            "Examples:\n"
            "  %s\n"
            "  %s demo.zrp --execution-mode binary -- arg1 -x\n"
            "  %s --compile demo.zrp --run -- arg1 -x\n"
            "  %s --dump-zrp-metadata module.zrp\n"
            "  %s --diff-zrp-metadata before.zrp after.zrp\n"
            "  %s --check-zrp-metadata-version module.zrp\n"
            "  %s -e \"return 1;\" -- foo bar\n"
            "  %s --project demo.zrp -m tools.seed --execution-mode binary -- foo bar\n",
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name,
            name);
    if (requiredLength < 0) {
        return ZR_NULL;
    }

    buffer = (TZrChar *)malloc((size_t)requiredLength + 1u);
    if (buffer == ZR_NULL) {
        return ZR_NULL;
    }

    snprintf(buffer,
             (size_t)requiredLength + 1u,
             "Usage:\n"
             "  %s\n"
             "  %s <project.zrp> [run-options] [-- <args...>]\n"
             "  %s --compile <project.zrp> [compile-options] [--run [run-options]] [-- <args...>]\n"
             "  %s lint <project.zrp>\n"
             "  %s --dump-zrp-metadata <file>\n"
             "  %s --diff-zrp-metadata <before> <after>\n"
             "  %s --check-zrp-metadata-version <file>\n"
            "  %s migrate syntax <path> (--check|--write) [--format json|text]\n"
            "  %s explain optimize [filters]\n"
             "  zr test <project-or-module> [--filter <pattern>] [--jobs N] [--timeout <duration>] [--list]\n"
             "  %s -e <code> [-- <args...>]\n"
             "  %s -c <code> [-- <args...>]\n"
             "  %s --project <project.zrp> -m <module> [run-options] [-- <args...>]\n"
             "  %s -h | --help | -?\n"
             "  %s -V | --version\n"
             "\n"
             "Main Modes:\n"
             "  no arguments                      Start the REPL.\n"
             "  <project.zrp>                    Run the project entry from the .zrp file.\n"
             "  --compile <project.zrp>          Compile reachable project-local modules.\n"
             "  lint, --lint <project.zrp>       Check StrictNoGC source without writing or running a build.\n"
             "  --dump-zrp-metadata <file>       Print zrp metadata section bytes and counts.\n"
             "  --diff-zrp-metadata <a> <b>      Print zrp metadata section byte/count deltas.\n"
             "  --check-zrp-metadata-version <f> Check the zrp metadata header version and shape.\n"
            "  migrate syntax <path>             Report or safely apply current-parser migration edits.\n"
            "  explain optimize                  Show canonical optimization remarks (use --json for JSON).\n"
             "  -e <code>, -c <code>             Execute inline source with a bare global runtime.\n"
             "  --project <project.zrp> -m <m>   Run a specific module entry inside the project.\n"
             "\n"
             "Modifiers:\n"
             "  -i, --interactive                Run the selected mode, then enter a fresh REPL.\n"
             "  --tui                            Start the REPL in the full-screen terminal UI.\n"
             "  --jit off|quick|tiered           Request background native compilation (default off).\n"
             "  --jit-stats                      Report native execution counts on stderr.\n"
             "  --execution-mode <mode>          Select interp or binary for active run paths.\n"
             "  --emit-executed-via              Print executed_via=<mode> after a successful run.\n"
             "  --debug                          Start the project under the ZR debugger agent.\n"
             "  --debug-address <addr>           Bind the debugger agent to the given host:port.\n"
             "  --debug-wait                     Wait for the debugger client before running user code.\n"
             "  --debug-print-endpoint           Print the resolved debugger endpoint after startup.\n"
             "  --profile[=out]                  Collect deterministic and sampling profiling data.\n"
             "  --coverage[=out]                 Collect executable line coverage data.\n"
             "  --dump-bytecode <out>            Write bytecode disassembly for the loaded entry function.\n"
             "  --heap-summary[=out]             Print or write heap and GC summary after a successful run.\n"
             "  --intermediate                   Also emit .zri files next to .zro outputs.\n"
             "  --emit-zrm                       Pack reachable .zro outputs and resources into a .zrm assembly.\n"
             "  --emit-aot-c                     Emit AOT C sources under the project binary directory.\n"
            "  --emit-aot-object                Emit native object files under aot_native/src; no C or LLVM tool runs.\n"
            "  --emit-aot-llvm                  Emit LLVM IR text under aot_llvm/src.\n"
            "  --aot-target <triple>            Target of the two options above; the default is the host.\n"
             "  --incremental                    Use manifest-based incremental compilation.\n"
            "  --require-strict-no-gc           Require StrictNoGC in the project manifest.\n"
             "  --run                            Run the compiled project after a successful compile.\n"
             "\n"
             "Passthrough:\n"
             "  Use -- to stop CLI parsing. Everything after -- is injected into zr.system.process.arguments.\n"
             "  The injected array starts with an entry identifier, then your passthrough arguments.\n"
             "\n"
             "Examples:\n"
             "  %s\n"
             "  %s demo.zrp --execution-mode binary -- arg1 -x\n"
             "  %s --compile demo.zrp --run -- arg1 -x\n"
             "  %s --dump-zrp-metadata module.zrp\n"
             "  %s --diff-zrp-metadata before.zrp after.zrp\n"
             "  %s --check-zrp-metadata-version module.zrp\n"
             "  %s -e \"return 1;\" -- foo bar\n"
             "  %s --project demo.zrp -m tools.seed --execution-mode binary -- foo bar\n",
            name,
            name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name,
             name);
    return buffer;
}

void ZrCli_Command_LogHelp(struct SZrState *state, TZrBool writeToStdErr, const TZrChar *programName) {
    TZrChar *text = zr_cli_command_format_help_text(programName);

    if (text == ZR_NULL) {
        return;
    }

    ZrCore_Log_Write(state,
                     ZR_LOG_LEVEL_INFO,
                     writeToStdErr ? ZR_OUTPUT_CHANNEL_STDERR : ZR_OUTPUT_CHANNEL_STDOUT,
                     ZR_OUTPUT_KIND_HELP,
                     text);
    free(text);
}

void ZrCli_Command_LogVersion(struct SZrState *state, TZrBool writeToStdErr) {
    ZrCore_Log_Printf(state,
                      ZR_LOG_LEVEL_INFO,
                      writeToStdErr ? ZR_OUTPUT_CHANNEL_STDERR : ZR_OUTPUT_CHANNEL_STDOUT,
                      ZR_OUTPUT_KIND_META,
                      "%s\n",
                      ZR_VM_VERSION_FULL);
}

TZrBool ZrCli_Command_Parse(int argc,
                            char **argv,
                            SZrCliCommand *outCommand,
                            TZrChar *errorBuffer,
                            TZrSize errorBufferSize) {
    EZrCliPrimaryMode primaryMode = ZR_CLI_PRIMARY_MODE_NONE;
    TZrBool interactiveRequested = ZR_FALSE;
    TZrBool tuiRequested = ZR_FALSE;
    TZrBool compileSeen = ZR_FALSE;
    TZrBool explicitProjectSeen = ZR_FALSE;
    TZrBool positionalSeen = ZR_FALSE;
    TZrBool testJobsSeen = ZR_FALSE;
    TZrBool testTimeoutSeen = ZR_FALSE;
    TZrBool executionModeSpecified = ZR_FALSE;
    TZrBool jitSpecified = ZR_FALSE;
    const TZrChar *compilePath = ZR_NULL;
    const TZrChar *explicitProjectPath = ZR_NULL;
    const TZrChar *positionalPath = ZR_NULL;
    const TZrChar *zrpMetadataPath = ZR_NULL;
    const TZrChar *zrpMetadataBeforePath = ZR_NULL;
    const TZrChar *zrpMetadataAfterPath = ZR_NULL;
    const TZrChar *zrpMetadataVersionCheckPath = ZR_NULL;
    int index;

    if (outCommand == ZR_NULL) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "Output command is required.");
        return ZR_FALSE;
    }

    zr_cli_command_init(outCommand);
    if (errorBuffer != ZR_NULL && errorBufferSize > 0) {
        errorBuffer[0] = '\0';
    }

    if (argc > 1) {
        const char *verb = argv[1];
        if (!strcmp(verb, "cache")) {
            if (argc < 3 || argc > 4 || strcmp(argv[2], "clean")) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "expected cache clean [project]"); return ZR_FALSE;
            }
            outCommand->mode = ZR_CLI_MODE_CACHE_CLEAN;
            outCommand->projectPath = argc == 4 ? argv[3] : "."; return ZR_TRUE;
        }
        if (!strcmp(verb, "help")) {
            if (argc > 3) { zr_cli_write_error(errorBuffer, errorBufferSize, "help takes at most one verb"); return ZR_FALSE; }
            outCommand->helpVerb = argc == 3 ? argv[2] : NULL;
            outCommand->mode = ZR_CLI_MODE_HELP; return ZR_TRUE;
        }
        if (!strcmp(verb, "new") && argc == 4 && !strcmp(argv[2], "--native-plugin") && argv[3][0] != '-') {
            outCommand->nativePlugin = ZR_TRUE; outCommand->mode = ZR_CLI_MODE_NEW;
            outCommand->projectPath = argv[3]; return ZR_TRUE;
        }
        if (!strcmp(verb, "new") || !strcmp(verb, "fmt") || !strcmp(verb, "check")) {
            if (argc > 3 || (argc < 3 && strcmp(verb, "check")) || (argc == 3 && argv[2][0] == '-')) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "%s expects one path or project name", verb); return ZR_FALSE;
            }
            outCommand->mode = !strcmp(verb, "new") ? ZR_CLI_MODE_NEW : !strcmp(verb, "fmt") ? ZR_CLI_MODE_FMT : ZR_CLI_MODE_CHECK;
            outCommand->projectPath = argc == 3 ? argv[2] : "."; return ZR_TRUE;
        }
        if (!strcmp(verb, "repl")) {
            if (argc == 3 && !strcmp(argv[2], "--tui")) {
                outCommand->mode = ZR_CLI_MODE_REPL;
                outCommand->preferTui = ZR_TRUE;
                return ZR_TRUE;
            }
            if (argc != 2) { zr_cli_write_error(errorBuffer, errorBufferSize, "repl takes no arguments except --tui"); return ZR_FALSE; }
            outCommand->mode = ZR_CLI_MODE_REPL; return ZR_TRUE;
        }
    }
    for (index = 1; index < argc; index++) {
        const TZrChar *argument = argv[index];

        if (!strcmp(argument, "--no-cache")) { outCommand->noCache = ZR_TRUE; continue; }
        if (index == 1 && !strcmp(argument, "run")) {
            if (argc == 2 || argv[2][0] == '-') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "run expects a file or project path"); return ZR_FALSE;
            }
            primaryMode = ZR_CLI_PRIMARY_MODE_POSITIONAL_PROJECT;
            positionalSeen = ZR_TRUE;
            positionalPath = argv[++index];
            continue;
        }
        if (index == 1 && !strcmp(argument, "build")) {
            primaryMode = ZR_CLI_PRIMARY_MODE_COMPILE;
            compileSeen = ZR_TRUE; outCommand->incremental = ZR_TRUE;
            compilePath = (index + 1 < argc && argv[index + 1][0] != '-') ? argv[++index] : ".";
            continue;
        }
        /* 分隔符后的借用 argv 原样交给运行时参数注入，不再解释为 CLI 选项。 */
        if (strcmp(argument, "--") == 0) {
            outCommand->programArgs = (const TZrChar *const *)(argv + index + 1);
            outCommand->programArgCount = (TZrSize)(argc - index - 1);
            break;
        }

        if (zr_cli_command_is_help_alias(argument)) {
            if (!zr_cli_command_set_primary_mode(&primaryMode,
                                                 ZR_CLI_PRIMARY_MODE_HELP,
                                                 argument,
                                                 errorBuffer,
                                                 errorBufferSize)) {
                return ZR_FALSE;
            }
            continue;
        }

        if (zr_cli_command_is_version_alias(argument)) {
            if (!zr_cli_command_set_primary_mode(&primaryMode,
                                                 ZR_CLI_PRIMARY_MODE_VERSION,
                                                 argument,
                                                 errorBuffer,
                                                 errorBufferSize)) {
                return ZR_FALSE;
            }
            continue;
        }

        if (strcmp(argument, "test") == 0) {
            if (!zr_cli_command_set_primary_mode(
                        &primaryMode,
                        ZR_CLI_PRIMARY_MODE_TEST,
                        "test",
                        errorBuffer,
                        errorBufferSize)) {
                return ZR_FALSE;
            }
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                outCommand->testPath = ".";
            } else outCommand->testPath = argv[++index];
            continue;
        }

        if (strcmp(argument, "explain") == 0) {
            int optionStart;

            if (!zr_cli_command_set_primary_mode(
                        &primaryMode,
                        ZR_CLI_PRIMARY_MODE_EXPLAIN_OPTIMIZE,
                        "explain optimize",
                        errorBuffer,
                        errorBufferSize)) {
                return ZR_FALSE;
            }
            if (index + 1 >= argc ||
                strcmp(argv[index + 1], "optimize") != 0) {
                zr_cli_write_error(errorBuffer,
                                    errorBufferSize,
                                    "explain requires the optimize subcommand");
                return ZR_FALSE;
            }

            /* The explain command owns its complete option grammar.  Stop
             * the general run/compile parser from interpreting filters such
             * as --reason or --range as unrelated runtime modifiers. */
            optionStart = index + 2;
            if (!ZrCli_ExplainOptimizeOptions_Parse(
                        argc - optionStart,
                        (const TZrChar *const *)(argv + optionStart),
                        &outCommand->explainOptimize,
                        errorBuffer,
                        errorBufferSize)) {
                return ZR_FALSE;
            }
            index = argc;
            break;
        }

        if (strcmp(argument, "--filter") == 0 || strcmp(argument, "--jobs") == 0 ||
            strcmp(argument, "--timeout") == 0 || strcmp(argument, "--list") == 0) {
            if (primaryMode != ZR_CLI_PRIMARY_MODE_TEST) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "%s requires test <project-or-module>", argument);
                return ZR_FALSE;
            }
            if (strcmp(argument, "--list") == 0) {
                if (outCommand->testList) {
                    zr_cli_write_error(errorBuffer, errorBufferSize, "Duplicate test option: --list");
                    return ZR_FALSE;
                }
                outCommand->testList = ZR_TRUE;
                continue;
            }
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing value after %s", argument);
                return ZR_FALSE;
            }
            if (strcmp(argument, "--filter") == 0) {
                if (outCommand->testFilter != ZR_NULL || argv[index + 1][0] == '\0') {
                    zr_cli_write_error(errorBuffer, errorBufferSize, "Invalid or duplicate test filter");
                    return ZR_FALSE;
                }
                outCommand->testFilter = argv[++index];
            } else if (strcmp(argument, "--jobs") == 0) {
                if (testJobsSeen) {
                    zr_cli_write_error(errorBuffer, errorBufferSize, "Duplicate test option: --jobs");
                    return ZR_FALSE;
                }
                if (!zr_cli_command_parse_positive_uint32(argv[++index], &outCommand->testJobs)) {
                    zr_cli_write_error(errorBuffer, errorBufferSize, "--jobs requires a positive integer");
                    return ZR_FALSE;
                }
                testJobsSeen = ZR_TRUE;
            } else {
                if (testTimeoutSeen) {
                    zr_cli_write_error(errorBuffer, errorBufferSize, "Duplicate test option: --timeout");
                    return ZR_FALSE;
                }
                if (!zr_cli_command_parse_duration_milliseconds(
                            argv[++index], &outCommand->testTimeoutMilliseconds)) {
                    zr_cli_write_error(
                            errorBuffer,
                            errorBufferSize,
                            "--timeout requires a positive duration using ms, s, or m");
                    return ZR_FALSE;
                }
                testTimeoutSeen = ZR_TRUE;
            }
            continue;
        }

        if (strcmp(argument, "migrate") == 0) {
            if (!zr_cli_command_set_primary_mode(&primaryMode,
                                                 ZR_CLI_PRIMARY_MODE_MIGRATE_SYNTAX,
                                                 "migrate syntax",
                                                 errorBuffer,
                                                 errorBufferSize)) {
                return ZR_FALSE;
            }
            if (index + 1 >= argc || strcmp(argv[index + 1], "syntax") != 0) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "migrate requires the syntax subcommand");
                return ZR_FALSE;
            }
            if (index + 2 >= argc || argv[index + 2][0] == '-') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing <path> after migrate syntax");
                return ZR_FALSE;
            }
            outCommand->migrationPath = argv[index + 2];
            index += 2;
            continue;
        }

        if (strcmp(argument, "--check") == 0 || strcmp(argument, "--write") == 0 ||
            strcmp(argument, "--include-generated") == 0 || strcmp(argument, "--format") == 0 ||
            strncmp(argument, "--format=", strlen("--format=")) == 0 ||
            strcmp(argument, "--language-from") == 0 || strcmp(argument, "--language-to") == 0) {
            const TZrChar *value = ZR_NULL;

            if (primaryMode != ZR_CLI_PRIMARY_MODE_MIGRATE_SYNTAX) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "%s requires migrate syntax", argument);
                return ZR_FALSE;
            }
            if (strcmp(argument, "--check") == 0) {
                if (outCommand->migrationCheck) {
                    zr_cli_write_error(errorBuffer, errorBufferSize, "Duplicate migration option: --check");
                    return ZR_FALSE;
                }
                outCommand->migrationCheck = ZR_TRUE;
                continue;
            }
            if (strcmp(argument, "--write") == 0) {
                if (outCommand->migrationWrite) {
                    zr_cli_write_error(errorBuffer, errorBufferSize, "Duplicate migration option: --write");
                    return ZR_FALSE;
                }
                outCommand->migrationWrite = ZR_TRUE;
                continue;
            }
            if (strcmp(argument, "--include-generated") == 0) {
                if (outCommand->migrationIncludeGenerated) {
                    zr_cli_write_error(errorBuffer, errorBufferSize, "Duplicate migration option: --include-generated");
                    return ZR_FALSE;
                }
                outCommand->migrationIncludeGenerated = ZR_TRUE;
                continue;
            }
            if (strncmp(argument, "--format=", strlen("--format=")) == 0) {
                value = argument + strlen("--format=");
            } else {
                if (index + 1 >= argc || argv[index + 1][0] == '-') {
                    zr_cli_write_error(errorBuffer, errorBufferSize, "Missing value after %s", argument);
                    return ZR_FALSE;
                }
                value = argv[++index];
            }
            if (strcmp(argument, "--format") == 0 || strncmp(argument, "--format=", strlen("--format=")) == 0) {
                if (strcmp(value, "json") == 0) {
                    outCommand->migrationFormat = ZR_CLI_MIGRATION_FORMAT_JSON;
                } else if (strcmp(value, "text") == 0) {
                    outCommand->migrationFormat = ZR_CLI_MIGRATION_FORMAT_TEXT;
                } else {
                    zr_cli_write_error(errorBuffer, errorBufferSize, "Unsupported migration format: %s", value);
                    return ZR_FALSE;
                }
                continue;
            }
            if (strcmp(argument, "--language-from") == 0 && strcmp(value, "legacy") != 0) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Migration language-from must be legacy");
                return ZR_FALSE;
            }
            if (strcmp(argument, "--language-to") == 0 && strcmp(value, "current") != 0) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Migration language-to must be current");
                return ZR_FALSE;
            }
            continue;
        }

        if (strcmp(argument, "lint") == 0 || strcmp(argument, "--lint") == 0) {
            if (!zr_cli_command_set_primary_mode(&primaryMode, ZR_CLI_PRIMARY_MODE_LINT, argument,
                                                 errorBuffer, errorBufferSize)) {
                return ZR_FALSE;
            }
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing <project.zrp> after %s", argument);
                return ZR_FALSE;
            }
            outCommand->projectPath = argv[++index];
            continue;
        }

        if (strcmp(argument, "--compile") == 0) {
            if (!zr_cli_command_set_primary_mode(&primaryMode,
                                                 ZR_CLI_PRIMARY_MODE_COMPILE,
                                                 "--compile",
                                                 errorBuffer,
                                                 errorBufferSize)) {
                return ZR_FALSE;
            }
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing <project.zrp> after --compile");
                return ZR_FALSE;
            }

            compileSeen = ZR_TRUE;
            compilePath = argv[++index];
            continue;
        }

        if (strcmp(argument, "--project") == 0) {
            if (!zr_cli_command_set_primary_mode(&primaryMode,
                                                 ZR_CLI_PRIMARY_MODE_PROJECT,
                                                 "--project",
                                                 errorBuffer,
                                                 errorBufferSize)) {
                return ZR_FALSE;
            }
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing <project.zrp> after --project");
                return ZR_FALSE;
            }

            explicitProjectSeen = ZR_TRUE;
            explicitProjectPath = argv[++index];
            continue;
        }

        if (strcmp(argument, "--dump-zrp-metadata") == 0) {
            if (!zr_cli_command_set_primary_mode(&primaryMode,
                                                 ZR_CLI_PRIMARY_MODE_DUMP_ZRP_METADATA,
                                                 "--dump-zrp-metadata",
                                                 errorBuffer,
                                                 errorBufferSize)) {
                return ZR_FALSE;
            }
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing <file> after --dump-zrp-metadata");
                return ZR_FALSE;
            }

            zrpMetadataPath = argv[++index];
            continue;
        }

        if (strcmp(argument, "--diff-zrp-metadata") == 0) {
            if (!zr_cli_command_set_primary_mode(&primaryMode,
                                                 ZR_CLI_PRIMARY_MODE_DIFF_ZRP_METADATA,
                                                 "--diff-zrp-metadata",
                                                 errorBuffer,
                                                 errorBufferSize)) {
                return ZR_FALSE;
            }
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing <before> after --diff-zrp-metadata");
                return ZR_FALSE;
            }
            zrpMetadataBeforePath = argv[++index];
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                zr_cli_write_error(errorBuffer,
                                   errorBufferSize,
                                   "Missing <after> after --diff-zrp-metadata <before>");
                return ZR_FALSE;
            }
            zrpMetadataAfterPath = argv[++index];
            continue;
        }

        if (strcmp(argument, "--check-zrp-metadata-version") == 0) {
            if (!zr_cli_command_set_primary_mode(&primaryMode,
                                                 ZR_CLI_PRIMARY_MODE_CHECK_ZRP_METADATA_VERSION,
                                                 "--check-zrp-metadata-version",
                                                 errorBuffer,
                                                 errorBufferSize)) {
                return ZR_FALSE;
            }
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                zr_cli_write_error(errorBuffer,
                                   errorBufferSize,
                                   "Missing <file> after --check-zrp-metadata-version");
                return ZR_FALSE;
            }

            zrpMetadataVersionCheckPath = argv[++index];
            continue;
        }

        if (strcmp(argument, "-e") == 0 || strcmp(argument, "-c") == 0) {
            if (!zr_cli_command_set_primary_mode(&primaryMode,
                                                 ZR_CLI_PRIMARY_MODE_INLINE,
                                                 argument,
                                                 errorBuffer,
                                                 errorBufferSize)) {
                return ZR_FALSE;
            }
            if (index + 1 >= argc) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing inline code after %s", argument);
                return ZR_FALSE;
            }

            outCommand->inlineModeAlias = argument;
            outCommand->inlineCode = argv[++index];
            continue;
        }

        if (strcmp(argument, "-m") == 0) {
            if (outCommand->moduleName != ZR_NULL) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Duplicate mode option: -m");
                return ZR_FALSE;
            }
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing <module> after -m");
                return ZR_FALSE;
            }

            outCommand->moduleName = argv[++index];
            continue;
        }

        if (strcmp(argument, "-i") == 0 || strcmp(argument, "--interactive") == 0) {
            interactiveRequested = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--tui") == 0) {
            tuiRequested = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--intermediate") == 0) {
            outCommand->emitIntermediate = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--emit-zrm") == 0) {
            outCommand->emitZrm = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--emit-aot-c") == 0) {
            outCommand->emitAotC = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--emit-aot-object") == 0) {
            outCommand->emitAotObject = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--emit-aot-llvm") == 0) {
            outCommand->emitAotLlvm = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--aot-target") == 0) {
            if (index + 1 >= argc || argv[index + 1][0] == '-' || argv[index + 1][0] == '\0') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing <triple> after --aot-target");
                return ZR_FALSE;
            }
            outCommand->aotTargetTriple = argv[++index];
            continue;
        }

        if (strcmp(argument, "--require-strict-no-gc") == 0) {
            outCommand->requireStrictNoGc = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--incremental") == 0) {
            outCommand->incremental = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--run") == 0) {
            outCommand->runAfterCompile = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--emit-executed-via") == 0) {
            outCommand->emitExecutedVia = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--debug") == 0) {
            outCommand->debugEnabled = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--debug-wait") == 0) {
            outCommand->debugWait = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--debug-print-endpoint") == 0) {
            outCommand->debugPrintEndpoint = ZR_TRUE;
            continue;
        }

        if (strcmp(argument, "--debug-address") == 0) {
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing address after --debug-address");
                return ZR_FALSE;
            }

            outCommand->debugAddress = argv[++index];
            continue;
        }

        if (strcmp(argument, "--profile") == 0) {
            outCommand->profileEnabled = ZR_TRUE;
            outCommand->profileOutputPath = ZR_NULL;
            continue;
        }

        if (strncmp(argument, "--profile=", 10u) == 0) {
            if (argument[10] == '\0') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing output path after --profile=");
                return ZR_FALSE;
            }
            outCommand->profileEnabled = ZR_TRUE;
            outCommand->profileOutputPath = argument + 10;
            continue;
        }

        if (strcmp(argument, "--coverage") == 0) {
            outCommand->coverageEnabled = ZR_TRUE;
            outCommand->coverageOutputPath = ZR_NULL;
            continue;
        }

        if (strncmp(argument, "--coverage=", 11u) == 0) {
            if (argument[11] == '\0') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing output path after --coverage=");
                return ZR_FALSE;
            }
            outCommand->coverageEnabled = ZR_TRUE;
            outCommand->coverageOutputPath = argument + 11;
            continue;
        }

        if (strcmp(argument, "--dump-bytecode") == 0) {
            if (index + 1 >= argc || argv[index + 1][0] == '-') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing output path after --dump-bytecode");
                return ZR_FALSE;
            }
            outCommand->dumpBytecodeEnabled = ZR_TRUE;
            outCommand->dumpBytecodeOutputPath = argv[++index];
            continue;
        }

        if (strcmp(argument, "--heap-summary") == 0) {
            outCommand->heapSummaryEnabled = ZR_TRUE;
            outCommand->heapSummaryOutputPath = ZR_NULL;
            continue;
        }

        if (strncmp(argument, "--heap-summary=", 15u) == 0) {
            if (argument[15] == '\0') {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing output path after --heap-summary=");
                return ZR_FALSE;
            }
            outCommand->heapSummaryEnabled = ZR_TRUE;
            outCommand->heapSummaryOutputPath = argument + 15;
            continue;
        }

        if (!strcmp(argument, "--jit-stats")) {
            outCommand->jitStats = ZR_TRUE;
            continue;
        }
        if (!strcmp(argument, "--jit")) {
            if (jitSpecified || ++index >= argc || (strcmp(argv[index], "off") &&
                strcmp(argv[index], "quick") && strcmp(argv[index], "tiered"))) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Expected one --jit off|quick|tiered");
                return ZR_FALSE;
            }
            jitSpecified = ZR_TRUE;
            outCommand->jitMode = !strcmp(argv[index], "quick") ? 1u : !strcmp(argv[index], "tiered") ? 2u : 0u;
            continue;
        }
        if (strcmp(argument, "--execution-mode") == 0) {
            if (index + 1 >= argc) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Missing execution mode after --execution-mode");
                return ZR_FALSE;
            }
            if (!zr_cli_command_parse_execution_mode(argv[index + 1], &outCommand->executionMode)) {
                zr_cli_write_error(errorBuffer, errorBufferSize, "Unknown execution mode: %s", argv[index + 1]);
                return ZR_FALSE;
            }
            executionModeSpecified = ZR_TRUE;
            index += 1;
            continue;
        }

        if (argument[0] == '-') {
            zr_cli_write_error(errorBuffer, errorBufferSize, "Unknown option: %s", argument);
            return ZR_FALSE;
        }

        if (positionalSeen) {
            zr_cli_write_error(errorBuffer, errorBufferSize, "Unexpected positional argument: %s", argument);
            return ZR_FALSE;
        }

        if (!zr_cli_command_set_primary_mode(&primaryMode,
                                             ZR_CLI_PRIMARY_MODE_POSITIONAL_PROJECT,
                                             argument,
                                             errorBuffer,
                                             errorBufferSize)) {
            return ZR_FALSE;
        }

        positionalSeen = ZR_TRUE;
        positionalPath = argument;
    }

    if (!compileSeen && (outCommand->emitAotObject || outCommand->emitAotLlvm || outCommand->aotTargetTriple != ZR_NULL)) {
        zr_cli_write_error(errorBuffer, errorBufferSize,
                           "--emit-aot-object, --emit-aot-llvm, and --aot-target require --compile <project.zrp>");
        return ZR_FALSE;
    }
    if (outCommand->aotTargetTriple != ZR_NULL && !outCommand->emitAotObject && !outCommand->emitAotLlvm) {
        zr_cli_write_error(errorBuffer, errorBufferSize,
                           "--aot-target requires --emit-aot-object or --emit-aot-llvm");
        return ZR_FALSE;
    }

    if (primaryMode == ZR_CLI_PRIMARY_MODE_LINT) {
        if (interactiveRequested || executionModeSpecified || outCommand->programArgs != ZR_NULL ||
            outCommand->moduleName != ZR_NULL || outCommand->runAfterCompile || outCommand->emitExecutedVia ||
            outCommand->emitIntermediate || outCommand->emitZrm || outCommand->emitAotC || outCommand->incremental ||
            outCommand->debugEnabled || outCommand->debugWait || outCommand->debugPrintEndpoint ||
            outCommand->debugAddress != ZR_NULL || outCommand->profileEnabled || outCommand->coverageEnabled ||
            outCommand->dumpBytecodeEnabled || outCommand->heapSummaryEnabled) {
            zr_cli_write_error(errorBuffer, errorBufferSize, "lint cannot be combined with run or build options");
            return ZR_FALSE;
        }
        outCommand->mode = ZR_CLI_MODE_LINT_PROJECT;
        return ZR_TRUE;
    }

    if ((jitSpecified || outCommand->jitStats) && primaryMode != ZR_CLI_PRIMARY_MODE_PROJECT &&
        primaryMode != ZR_CLI_PRIMARY_MODE_POSITIONAL_PROJECT &&
        !(primaryMode == ZR_CLI_PRIMARY_MODE_COMPILE && outCommand->runAfterCompile)) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "JIT options require a project run");
        return ZR_FALSE;
    }
    if (outCommand->requireStrictNoGc && primaryMode != ZR_CLI_PRIMARY_MODE_COMPILE &&
        primaryMode != ZR_CLI_PRIMARY_MODE_PROJECT && primaryMode != ZR_CLI_PRIMARY_MODE_POSITIONAL_PROJECT) {
        zr_cli_write_error(errorBuffer, errorBufferSize,
                           "--require-strict-no-gc requires a project run or compile command");
        return ZR_FALSE;
    }

    if (!outCommand->debugEnabled &&
        (outCommand->debugAddress != ZR_NULL || outCommand->debugWait || outCommand->debugPrintEndpoint)) {
        zr_cli_write_error(errorBuffer,
                           errorBufferSize,
                           "--debug-address, --debug-wait, and --debug-print-endpoint require --debug");
        return ZR_FALSE;
    }

    if (outCommand->profileEnabled && outCommand->debugEnabled) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "--profile cannot be combined with --debug");
        return ZR_FALSE;
    }

    if (outCommand->coverageEnabled && outCommand->debugEnabled) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "--coverage cannot be combined with --debug");
        return ZR_FALSE;
    }

    if (outCommand->coverageEnabled && outCommand->profileEnabled) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "--coverage cannot be combined with --profile");
        return ZR_FALSE;
    }

    if (!compileSeen &&
        (outCommand->emitIntermediate || outCommand->emitZrm || outCommand->emitAotC ||
         outCommand->incremental || outCommand->runAfterCompile)) {
        zr_cli_write_error(errorBuffer,
                           errorBufferSize,
                           "--run, --intermediate, --emit-zrm, --emit-aot-c, and --incremental require --compile <project.zrp>");
        return ZR_FALSE;
    }

    if (primaryMode == ZR_CLI_PRIMARY_MODE_EXPLAIN_OPTIMIZE) {
        if (interactiveRequested || outCommand->programArgCount > 0 ||
            compileSeen || explicitProjectSeen || positionalSeen ||
            outCommand->moduleName != ZR_NULL ||
            outCommand->emitIntermediate || outCommand->emitZrm ||
            outCommand->emitAotC || outCommand->incremental ||
            outCommand->runAfterCompile || outCommand->emitExecutedVia ||
            outCommand->debugEnabled || outCommand->debugWait ||
            outCommand->debugPrintEndpoint || outCommand->debugAddress != ZR_NULL ||
            outCommand->profileEnabled || outCommand->coverageEnabled ||
            outCommand->dumpBytecodeEnabled || outCommand->heapSummaryEnabled ||
            outCommand->executionMode != ZR_CLI_EXECUTION_MODE_INTERP) {
            zr_cli_write_error(errorBuffer,
                               errorBufferSize,
                               "explain optimize cannot be combined with run, compile, or runtime modifiers");
            return ZR_FALSE;
        }
    }

    if (primaryMode == ZR_CLI_PRIMARY_MODE_HELP) {
        if (interactiveRequested || tuiRequested || outCommand->emitIntermediate || outCommand->emitZrm || outCommand->emitAotC ||
            outCommand->incremental || outCommand->runAfterCompile ||
            outCommand->emitExecutedVia ||
            outCommand->debugEnabled || outCommand->debugWait || outCommand->debugPrintEndpoint ||
            outCommand->profileEnabled || outCommand->coverageEnabled || outCommand->dumpBytecodeEnabled ||
            outCommand->heapSummaryEnabled ||
            outCommand->debugAddress != ZR_NULL || outCommand->executionMode != ZR_CLI_EXECUTION_MODE_INTERP ||
            outCommand->moduleName != ZR_NULL || outCommand->programArgCount > 0) {
            zr_cli_write_error(errorBuffer, errorBufferSize, "--help cannot be combined with other options");
            return ZR_FALSE;
        }

        outCommand->mode = ZR_CLI_MODE_HELP;
        return ZR_TRUE;
    }

    if (primaryMode == ZR_CLI_PRIMARY_MODE_VERSION) {
        if (interactiveRequested || tuiRequested || outCommand->emitIntermediate || outCommand->emitZrm || outCommand->emitAotC ||
            outCommand->incremental || outCommand->runAfterCompile ||
            outCommand->emitExecutedVia ||
            outCommand->debugEnabled || outCommand->debugWait || outCommand->debugPrintEndpoint ||
            outCommand->profileEnabled || outCommand->coverageEnabled || outCommand->dumpBytecodeEnabled ||
            outCommand->heapSummaryEnabled ||
            outCommand->debugAddress != ZR_NULL || outCommand->executionMode != ZR_CLI_EXECUTION_MODE_INTERP ||
            outCommand->moduleName != ZR_NULL || outCommand->programArgCount > 0) {
            zr_cli_write_error(errorBuffer, errorBufferSize, "--version cannot be combined with other options");
            return ZR_FALSE;
        }

        outCommand->mode = ZR_CLI_MODE_VERSION;
        return ZR_TRUE;
    }

    if (compileSeen && outCommand->moduleName != ZR_NULL) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "-m cannot be combined with --compile");
        return ZR_FALSE;
    }

    if (explicitProjectSeen && outCommand->moduleName == ZR_NULL) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "--project requires -m <module>");
        return ZR_FALSE;
    }

    if (!explicitProjectSeen && outCommand->moduleName != ZR_NULL) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "-m requires --project <project.zrp>");
        return ZR_FALSE;
    }

    if (primaryMode == ZR_CLI_PRIMARY_MODE_INLINE &&
        (outCommand->emitIntermediate || outCommand->emitZrm || outCommand->emitAotC ||
         outCommand->incremental || outCommand->runAfterCompile ||
         outCommand->emitExecutedVia ||
         outCommand->debugEnabled || outCommand->debugWait || outCommand->debugPrintEndpoint ||
         outCommand->profileEnabled || outCommand->coverageEnabled || outCommand->dumpBytecodeEnabled ||
         outCommand->heapSummaryEnabled ||
         outCommand->debugAddress != ZR_NULL || outCommand->executionMode != ZR_CLI_EXECUTION_MODE_INTERP ||
         outCommand->moduleName != ZR_NULL || compileSeen || explicitProjectSeen)) {
        zr_cli_write_error(errorBuffer,
                           errorBufferSize,
                           "Inline -e/-c mode does not support compile, debug, module, or execution-mode options");
        return ZR_FALSE;
    }

    if (primaryMode == ZR_CLI_PRIMARY_MODE_DUMP_ZRP_METADATA &&
        (interactiveRequested || outCommand->emitIntermediate || outCommand->emitZrm || outCommand->emitAotC ||
         outCommand->incremental || outCommand->runAfterCompile ||
         outCommand->emitExecutedVia ||
         outCommand->debugEnabled || outCommand->debugWait || outCommand->debugPrintEndpoint ||
         outCommand->profileEnabled || outCommand->coverageEnabled || outCommand->dumpBytecodeEnabled ||
         outCommand->heapSummaryEnabled ||
         outCommand->debugAddress != ZR_NULL || outCommand->executionMode != ZR_CLI_EXECUTION_MODE_INTERP ||
         outCommand->moduleName != ZR_NULL || outCommand->programArgCount > 0 ||
         compileSeen || explicitProjectSeen || positionalSeen)) {
        zr_cli_write_error(errorBuffer,
                           errorBufferSize,
                           "--dump-zrp-metadata cannot be combined with run, compile, debug, or output modifiers");
        return ZR_FALSE;
    }

    if (primaryMode == ZR_CLI_PRIMARY_MODE_DIFF_ZRP_METADATA &&
        (interactiveRequested || outCommand->emitIntermediate || outCommand->emitZrm || outCommand->emitAotC ||
         outCommand->incremental || outCommand->runAfterCompile ||
         outCommand->emitExecutedVia ||
         outCommand->debugEnabled || outCommand->debugWait || outCommand->debugPrintEndpoint ||
         outCommand->profileEnabled || outCommand->coverageEnabled || outCommand->dumpBytecodeEnabled ||
         outCommand->heapSummaryEnabled ||
         outCommand->debugAddress != ZR_NULL || outCommand->executionMode != ZR_CLI_EXECUTION_MODE_INTERP ||
         outCommand->moduleName != ZR_NULL || outCommand->programArgCount > 0 ||
         compileSeen || explicitProjectSeen || positionalSeen)) {
        zr_cli_write_error(errorBuffer,
                           errorBufferSize,
                           "--diff-zrp-metadata cannot be combined with run, compile, debug, or output modifiers");
        return ZR_FALSE;
    }

    if (primaryMode == ZR_CLI_PRIMARY_MODE_CHECK_ZRP_METADATA_VERSION &&
        (interactiveRequested || outCommand->emitIntermediate || outCommand->emitZrm || outCommand->emitAotC ||
         outCommand->incremental || outCommand->runAfterCompile ||
         outCommand->emitExecutedVia ||
         outCommand->debugEnabled || outCommand->debugWait || outCommand->debugPrintEndpoint ||
         outCommand->profileEnabled || outCommand->coverageEnabled || outCommand->dumpBytecodeEnabled ||
         outCommand->heapSummaryEnabled ||
         outCommand->debugAddress != ZR_NULL || outCommand->executionMode != ZR_CLI_EXECUTION_MODE_INTERP ||
         outCommand->moduleName != ZR_NULL || outCommand->programArgCount > 0 ||
         compileSeen || explicitProjectSeen || positionalSeen)) {
        zr_cli_write_error(errorBuffer,
                           errorBufferSize,
                           "--check-zrp-metadata-version cannot be combined with run, compile, debug, or output modifiers");
        return ZR_FALSE;
    }

    if (primaryMode == ZR_CLI_PRIMARY_MODE_MIGRATE_SYNTAX &&
        (interactiveRequested || outCommand->emitIntermediate || outCommand->emitZrm || outCommand->emitAotC ||
         outCommand->incremental || outCommand->runAfterCompile || outCommand->emitExecutedVia ||
         outCommand->debugEnabled || outCommand->debugWait || outCommand->debugPrintEndpoint ||
         outCommand->profileEnabled || outCommand->coverageEnabled || outCommand->dumpBytecodeEnabled ||
         outCommand->heapSummaryEnabled || outCommand->debugAddress != ZR_NULL ||
         outCommand->executionMode != ZR_CLI_EXECUTION_MODE_INTERP || outCommand->moduleName != ZR_NULL ||
         outCommand->programArgCount > 0 || compileSeen || explicitProjectSeen || positionalSeen)) {
        zr_cli_write_error(errorBuffer,
                           errorBufferSize,
                           "migrate syntax cannot be combined with run, compile, debug, or output modifiers");
        return ZR_FALSE;
    }

    if (primaryMode == ZR_CLI_PRIMARY_MODE_TEST &&
        (interactiveRequested || outCommand->emitIntermediate || outCommand->emitZrm || outCommand->emitAotC ||
         outCommand->incremental || outCommand->runAfterCompile || outCommand->emitExecutedVia ||
         outCommand->debugEnabled || outCommand->debugWait || outCommand->debugPrintEndpoint ||
         outCommand->profileEnabled || outCommand->coverageEnabled || outCommand->dumpBytecodeEnabled ||
         outCommand->heapSummaryEnabled || outCommand->debugAddress != ZR_NULL ||
         outCommand->executionMode != ZR_CLI_EXECUTION_MODE_INTERP || outCommand->moduleName != ZR_NULL ||
         outCommand->programArgCount > 0 || compileSeen || explicitProjectSeen || positionalSeen)) {
        zr_cli_write_error(
                errorBuffer,
                errorBufferSize,
                "test cannot be combined with run, compile, debug, profiling, or output modifiers");
        return ZR_FALSE;
    }
    if (primaryMode == ZR_CLI_PRIMARY_MODE_MIGRATE_SYNTAX &&
        (outCommand->migrationCheck == outCommand->migrationWrite)) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "migrate syntax requires exactly one of --check or --write");
        return ZR_FALSE;
    }

    if (compileSeen && !outCommand->runAfterCompile &&
        (outCommand->emitExecutedVia || outCommand->debugEnabled ||
         outCommand->profileEnabled || outCommand->coverageEnabled || outCommand->dumpBytecodeEnabled ||
         outCommand->heapSummaryEnabled ||
         outCommand->executionMode != ZR_CLI_EXECUTION_MODE_INTERP || outCommand->programArgCount > 0)) {
        zr_cli_write_error(errorBuffer,
                           errorBufferSize,
                           "--execution-mode, --emit-executed-via, --debug, --profile, --coverage, --dump-bytecode, --heap-summary, and user program arguments require an active run path");
        return ZR_FALSE;
    }

    if (primaryMode == ZR_CLI_PRIMARY_MODE_NONE &&
        (outCommand->emitExecutedVia || outCommand->debugEnabled ||
         outCommand->profileEnabled || outCommand->coverageEnabled || outCommand->dumpBytecodeEnabled ||
         outCommand->heapSummaryEnabled ||
         outCommand->executionMode != ZR_CLI_EXECUTION_MODE_INTERP || outCommand->programArgCount > 0)) {
        zr_cli_write_error(errorBuffer,
                           errorBufferSize,
                           "--execution-mode, --emit-executed-via, --debug, --profile, --coverage, --dump-bytecode, --heap-summary, and user program arguments require a project run path");
        return ZR_FALSE;
    }

    if (tuiRequested && primaryMode != ZR_CLI_PRIMARY_MODE_NONE && !interactiveRequested) {
        zr_cli_write_error(errorBuffer, errorBufferSize, "--tui requires the REPL or --interactive");
        return ZR_FALSE;
    }
    if (tuiRequested && interactiveRequested) {
        outCommand->preferTui = ZR_TRUE;
    }

    switch (primaryMode) {
        case ZR_CLI_PRIMARY_MODE_INLINE:
            if (interactiveRequested) {
                outCommand->interactiveAfterRun = ZR_TRUE;
            }
            outCommand->mode = ZR_CLI_MODE_RUN_INLINE;
            return ZR_TRUE;

        case ZR_CLI_PRIMARY_MODE_DUMP_ZRP_METADATA:
            outCommand->mode = ZR_CLI_MODE_DUMP_ZRP_METADATA;
            outCommand->zrpMetadataPath = zrpMetadataPath;
            return ZR_TRUE;

        case ZR_CLI_PRIMARY_MODE_DIFF_ZRP_METADATA:
            outCommand->mode = ZR_CLI_MODE_DIFF_ZRP_METADATA;
            outCommand->zrpMetadataBeforePath = zrpMetadataBeforePath;
            outCommand->zrpMetadataAfterPath = zrpMetadataAfterPath;
            return ZR_TRUE;

        case ZR_CLI_PRIMARY_MODE_CHECK_ZRP_METADATA_VERSION:
            outCommand->mode = ZR_CLI_MODE_CHECK_ZRP_METADATA_VERSION;
            outCommand->zrpMetadataVersionCheckPath = zrpMetadataVersionCheckPath;
            return ZR_TRUE;

        case ZR_CLI_PRIMARY_MODE_MIGRATE_SYNTAX:
            outCommand->mode = ZR_CLI_MODE_MIGRATE_SYNTAX;
            return ZR_TRUE;

        case ZR_CLI_PRIMARY_MODE_TEST:
            outCommand->mode = ZR_CLI_MODE_TEST;
            return ZR_TRUE;

        case ZR_CLI_PRIMARY_MODE_EXPLAIN_OPTIMIZE:
            outCommand->mode = ZR_CLI_MODE_EXPLAIN_OPTIMIZE;
            return ZR_TRUE;

        case ZR_CLI_PRIMARY_MODE_COMPILE:
            if (interactiveRequested && !outCommand->runAfterCompile) {
                zr_cli_write_error(errorBuffer,
                                   errorBufferSize,
                                   "--interactive cannot be combined with help, version, or compile-only paths");
                return ZR_FALSE;
            }
            if (outCommand->runAfterCompile && !executionModeSpecified) {
                outCommand->executionMode = ZR_CLI_EXECUTION_MODE_BINARY;
            }
            if (interactiveRequested) {
                outCommand->interactiveAfterRun = ZR_TRUE;
            }
            outCommand->mode = ZR_CLI_MODE_COMPILE_PROJECT;
            outCommand->projectPath = compilePath;
            return ZR_TRUE;

        case ZR_CLI_PRIMARY_MODE_PROJECT:
            if (interactiveRequested) {
                outCommand->interactiveAfterRun = ZR_TRUE;
            }
            outCommand->mode = ZR_CLI_MODE_RUN_PROJECT_MODULE;
            outCommand->projectPath = explicitProjectPath;
            return ZR_TRUE;

        case ZR_CLI_PRIMARY_MODE_POSITIONAL_PROJECT:
            if (interactiveRequested) {
                outCommand->interactiveAfterRun = ZR_TRUE;
            }
            outCommand->mode = ZR_CLI_MODE_RUN_PROJECT;
            outCommand->projectPath = positionalPath;
            return ZR_TRUE;

        case ZR_CLI_PRIMARY_MODE_NONE:
            if (tuiRequested) {
                outCommand->preferTui = ZR_TRUE;
            }
            outCommand->mode = ZR_CLI_MODE_REPL;
            return ZR_TRUE;

        case ZR_CLI_PRIMARY_MODE_HELP:
        case ZR_CLI_PRIMARY_MODE_VERSION:
        default:
            zr_cli_write_error(errorBuffer, errorBufferSize, "Unknown CLI parse state.");
            return ZR_FALSE;
    }
}
