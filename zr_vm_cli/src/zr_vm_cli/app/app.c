#include "app/app.h"
#include "runtime/startup_probe.h"

#include "command/command.h"
#include "commands/test_command.h"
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

static int zr_cli_app_maybe_run_interactive_tail(const SZrCliCommand *command, int result) {
    /* --interactive 在命令成功后启动独立 REPL 会话；项目/inline VM 已由运行器释放，
     * 因而此入口不承诺延续刚执行的状态。失败状态也必须原样返回给脚本调用方。 */
    if (result != 0 || command == ZR_NULL || !command->interactiveAfterRun) {
        return result;
    }

    return ZrCli_Repl_Run();
}

int ZrCli_App_Run(int argc, char **argv) {
    ZrCli_StartupProbe_Begin();
    SZrCliCommand command;
    TZrChar error[ZR_CLI_ERROR_BUFFER_LENGTH];

    if (!ZrCli_Command_Parse(argc, argv, &command, error, sizeof(error))) {
        ZrCore_Log_Error(ZR_NULL, "%s\n", error);
        ZrCli_Command_LogHelp(ZR_NULL, ZR_TRUE, argc > 0 ? argv[0] : "zr_vm_cli");
        return 1;
    }

    if (command.mode == ZR_CLI_MODE_COMPILE_PROJECT || command.mode == ZR_CLI_MODE_RUN_PROJECT ||
        command.mode == ZR_CLI_MODE_RUN_PROJECT_MODULE) {
        EZrLibrary_ProjectMemoryPolicy policy = ZrLibrary_Project_InspectFileMemoryPolicy(
                (TZrNativeString)command.projectPath);
        if (command.requireStrictNoGc && policy != ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC) {
            fprintf(stderr, "--require-strict-no-gc requires StrictNoGC: true in a version 3 project: %s\n",
                    command.projectPath);
            return 1;
        }
        if (policy == ZR_LIBRARY_PROJECT_MEMORY_POLICY_STRICT_NO_GC) {
            return ZrCli_Compiler_DispatchStrict(&command);
        }
    }

    switch (command.mode) {
        case ZR_CLI_MODE_HELP:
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
