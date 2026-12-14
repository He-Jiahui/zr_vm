#include "app/app.h"
#include "app/package_cli.h"
#include "runtime/startup_probe.h"
#include "runtime/cache_storage.h"

#include "command/command.h"
#include "commands/test_command.h"
#include "commands/source_tools.h"
#include "commands/explain_optimize_command.h"
#include "compiler/compiler.h"
#include "metadata/zrp_metadata_dump.h"
#include "migration/migration.h"
#include "repl/repl.h"
#include "runtime/runtime.h"
#include "zr_vm_cli/conf.h"
#include "zr_vm_core/log.h"
#include "zr_vm_library/project.h"

#include <stdio.h>
#include <string.h>
#include "zr_vm_library/file.h"

static int zr_cli_app_maybe_run_interactive_tail(const SZrCliCommand *command, int result) {
    /* --interactive 在命令成功后启动独立 REPL 会话；项目/inline VM 已由运行器释放，
     * 因而此入口不承诺延续刚执行的状态。失败状态也必须原样返回给脚本调用方。 */
    if (result != 0 || command == ZR_NULL || !command->interactiveAfterRun) {
        return result;
    }

    return ZrCli_Repl_Run();
}

/* The resolved path lives through dispatch, including StrictNoGC selection. */
static int resolve_project_input(const char *path, char *resolved, size_t capacity) {
    EZrLibrary_File_Exist kind = ZrLibrary_File_Exist((TZrNativeString)path);
    if (kind == ZR_LIBRARY_FILE_IS_DIRECTORY) {
        SZrLibrary_File_List list = {0};
        if (!ZrLibrary_File_Glob((TZrNativeString)path, "*.zrp", ZR_FALSE, &list)) {
            fprintf(stderr, "cannot list project directory: %s\n", path); return 1;
        }
        size_t matches = 0;
        for (size_t i = 0; i < list.count; ++i) {
            if (list.entries[i].existence != ZR_LIBRARY_FILE_IS_FILE) continue;
            ++matches;
            if (matches == 1) snprintf(resolved, capacity, "%s", list.entries[i].path);
        }
        if (matches == 0) fprintf(stderr, "no .zrp manifest in %s; specify a .zr file\n", path);
        if (matches > 1) {
            fprintf(stderr, "multiple .zrp manifests in %s; specify one:", path);
            for (size_t i = 0; i < list.count; ++i)
                if (list.entries[i].existence == ZR_LIBRARY_FILE_IS_FILE) fprintf(stderr, " %s", list.entries[i].path);
            fputc('\n', stderr);
        }
        ZrLibrary_File_List_Free(&list);
        return matches == 1 ? 0 : 2;
    }
    if (kind != ZR_LIBRARY_FILE_IS_FILE) { fprintf(stderr, "project input is not a regular file: %s\n", path); return 1; }
    const char *suffix = strrchr(path, '.');
    if (!suffix || (strcmp(suffix, ".zr") && strcmp(suffix, ".zrp"))) {
        fprintf(stderr, "expected .zr source, .zrp manifest or project directory: %s\n", path); return 2;
    }
    return ZrLibrary_File_NormalizePath((TZrNativeString)path, resolved, capacity) ? 0 : 1;
}

static const char *const verbs[][2] = {
    {"lint", "zr lint [--check|--fix] [--config file.zrlint] [file.zr|directory]\n"
             "zr lint <project.zrp>  (StrictNoGC)\n"
             "Check style without writing by default. --fix applies safe formatting changes."},
    {"run", "zr run <file.zr|directory|project.zrp> [-- args...]"},
    {"build", "zr build [project] [--emit-aot-c|--emit-zrm]"},
    {"add", "zr add <path|git-url[@rev]>"}, {"install", "zr install"},
    {"package", "zr package add <source> | restore | pack [project]"},
    {"test", "zr test [project-or-module] [--list|--filter pattern]"},
    {"cache", "zr cache clean [project]"}, {"new", "zr new [--native-plugin] <name>"}, {"fmt", "zr fmt <file.zr>"},
    {"check", "zr check [file.zr|directory|project.zrp]"}, {"repl", "zr repl"}, {"help", "zr help [verb]"}
};
static const char *verb_usage(const char *verb) {
    for (size_t i = 0; i < sizeof(verbs)/sizeof(verbs[0]); ++i) if (!strcmp(verbs[i][0], verb)) return verbs[i][1];
    return NULL;
}

int ZrCli_App_Run(int argc, char **argv) {
    ZrCli_StartupProbe_Begin();
    SZrCliCommand command;
    char resolved[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar error[ZR_CLI_ERROR_BUFFER_LENGTH];

    if (argc > 1) {
        int i = !strcmp(argv[1], "package") ? 2 : 1;
        const char *verb = i < argc ? argv[i] : "";
        if (i == 2 && !strcmp(verb, "pack") && argc <= 4) {
            char *publishArgs[] = {argv[0], "--compile", argc == 4 ? argv[3] : ".", "--emit-zrm", NULL};
            return ZrCli_App_Run(4, publishArgs);
        }
        if (!strcmp(verb, "add") && argc == i+2) return ZrCli_PackageCommand("add", argv[i+1]);
        if ((!strcmp(verb, "install") || (i == 2 && !strcmp(verb, "restore"))) && argc == i+1)
            return ZrCli_PackageCommand("install", NULL);
        if (i == 2 || !strcmp(verb, "add") || !strcmp(verb, "install")) {
            fprintf(stderr,"invalid package arguments\nsee `zr help %s`\n", argv[1]); return 2;
        }
    }
    if (!ZrCli_Command_Parse(argc, argv, &command, error, sizeof(error))) {
        fprintf(stderr, "%s\nsee `zr help %s`\n", error, argc > 1 && verb_usage(argv[1]) ? argv[1] : "run");
        return 2;
    }

    if (command.mode == ZR_CLI_MODE_TEST && ZrLibrary_File_Exist((TZrNativeString)command.testPath) == ZR_LIBRARY_FILE_IS_DIRECTORY) {
        int rc = resolve_project_input(command.testPath, resolved, sizeof(resolved));
        if (rc) return rc;
        command.testPath = resolved;
    }
    if (command.mode == ZR_CLI_MODE_CHECK || command.mode == ZR_CLI_MODE_COMPILE_PROJECT || command.mode == ZR_CLI_MODE_RUN_PROJECT ||
        command.mode == ZR_CLI_MODE_RUN_PROJECT_MODULE) {
        int inputStatus = resolve_project_input(command.projectPath, resolved, sizeof(resolved));
        if (inputStatus) return inputStatus;
        /* Preserve explicit file spellings in script arguments. */
        if (ZrLibrary_File_Exist((TZrNativeString)command.projectPath) == ZR_LIBRARY_FILE_IS_DIRECTORY)
            command.projectPath = resolved;
        size_t length = strlen(command.projectPath);
        EZrLibrary_ProjectMemoryPolicy policy = length >= 3 && strcmp(command.projectPath + length - 3, ".zr") == 0 ?
                ZR_LIBRARY_PROJECT_MEMORY_POLICY_MANAGED : ZrLibrary_Project_InspectFileMemoryPolicy(
                (TZrNativeString)command.projectPath);
        if (command.requireStrictNoGc && policy != ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC) {
            fprintf(stderr, "--require-strict-no-gc requires StrictNoGC: true in a version 3 project: %s\n",
                    command.projectPath);
            return 1;
        }
        if (policy == ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC) {
            if (command.mode == ZR_CLI_MODE_CHECK) return ZrCli_Compiler_LintStrictProject(command.projectPath);
            return ZrCli_Compiler_DispatchStrict(&command);
        }
    }

    switch (command.mode) {
        case ZR_CLI_MODE_CACHE_CLEAN: return ZrCli_CacheClean(command.projectPath);
        case ZR_CLI_MODE_NEW: return command.nativePlugin ? ZrCli_NewPlugin(command.projectPath) : ZrCli_NewProject(command.projectPath);
        case ZR_CLI_MODE_FMT: return ZrCli_FormatFile(command.projectPath);
        case ZR_CLI_MODE_LINT_SOURCE: return ZrCli_Lint(command.projectPath, command.lintConfig, command.lintFix);
        case ZR_CLI_MODE_CHECK: return ZrCli_Compiler_CheckProject(command.projectPath);
        case ZR_CLI_MODE_HELP:
            if (command.helpVerb) {
                const char *usage = verb_usage(command.helpVerb);
                if (!usage) { fprintf(stderr, "unknown help topic: %s\nsee `zr help`\n", command.helpVerb); return 2; }
                puts(usage); return 0;
            }
            if (argc > 1 && !strcmp(argv[1], "help")) {
                puts("ZR project and script tools. A bare path runs the program.");
                for (size_t i = 0; i < sizeof(verbs)/sizeof(verbs[0]); ++i) puts(verbs[i][1]);
                return 0;
            }
            ZrCli_Command_LogHelp(ZR_NULL, ZR_FALSE, argc > 0 ? argv[0] : "zr_vm_cli");
            return 0;

        case ZR_CLI_MODE_VERSION:
            ZrCli_Command_LogVersion(ZR_NULL, ZR_FALSE);
            return 0;

        case ZR_CLI_MODE_REPL:
            return ZrCli_Repl_Run();

        case ZR_CLI_MODE_RUN_PROJECT:
        case ZR_CLI_MODE_RUN_PROJECT_MODULE:
            return zr_cli_app_maybe_run_interactive_tail(&command, ZrCli_Runtime_RunProject(&command));

        case ZR_CLI_MODE_RUN_INLINE:
            return zr_cli_app_maybe_run_interactive_tail(&command, ZrCli_Runtime_RunInline(&command));

        case ZR_CLI_MODE_DUMP_ZRP_METADATA:
            return ZrCli_ZrpMetadataDump_RunPath(command.zrpMetadataPath, stdout, stderr);

        case ZR_CLI_MODE_DIFF_ZRP_METADATA:
            return ZrCli_ZrpMetadataDump_RunDiffPath(command.zrpMetadataBeforePath,
                                                    command.zrpMetadataAfterPath,
                                                    stdout,
                                                    stderr);

        case ZR_CLI_MODE_CHECK_ZRP_METADATA_VERSION:
            return ZrCli_ZrpMetadataDump_RunVersionCheckPath(command.zrpMetadataVersionCheckPath, stdout, stderr);

        case ZR_CLI_MODE_MIGRATE_SYNTAX:
            return ZrCli_Migration_Run(&command, stdout, stderr);

        case ZR_CLI_MODE_TEST:
            return ZrCli_TestCommand_Run(
                    &command,
                    argc > 0 ? argv[0] : "zr_vm_cli",
                    stdout,
                    stderr);

        case ZR_CLI_MODE_EXPLAIN_OPTIMIZE: {
            SZrOptimizationRemarkStore store;
            int result;

            /* Compilation owns the producer-side sink.  The standalone CLI
             * route deliberately starts with an empty, valid sink until a
             * compile/run command supplies a snapshot through the public
             * embedding API; it must never invent remarks from source text. */
            /* TODO: 独立子命令当前只读取本地新建的空 store，实际返回 0/0；核查命令
             * 契约是否需要接受持久化报告或接入编译产物，再以 CLI 集成测试验证。 */
            ZrCore_OptimizationRemarks_StoreInit(&store);
            result = ZrCli_ExplainOptimize_RunStore(
                    &store, &command.explainOptimize, stdout, stderr);
            ZrCore_OptimizationRemarks_StoreFree(&store);
            return result;
        }

        case ZR_CLI_MODE_LINT_PROJECT:
            return ZrCli_Compiler_LintStrictProject(command.projectPath);

        case ZR_CLI_MODE_COMPILE_PROJECT: {
            int compileResult = ZrCli_Compiler_CompileProject(&command);
            if (compileResult != 0) {
                return compileResult;
            }
            if (command.runAfterCompile) {
                return zr_cli_app_maybe_run_interactive_tail(&command, ZrCli_Runtime_RunProject(&command));
            }
            return 0;
        }

        default:
            ZrCore_Log_Error(ZR_NULL, "unknown CLI mode: %d\n", (int)command.mode);
            return 1;
    }
}
