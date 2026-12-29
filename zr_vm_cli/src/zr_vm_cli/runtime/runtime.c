#include "runtime/runtime.h"
#if ZR_CLI_HAS_JIT
#include "zr_vm_jit/tiered.h"
#endif
#include <inttypes.h>
#include "runtime/startup_probe.h"
#include "runtime/cache_storage.h"

#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>

#include "project/project.h"
#include "zr_vm_core/closure.h"
#include "zr_vm_core/debug.h"
#include "zr_vm_core/exception.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/gc.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/log.h"
#include "zr_vm_core/module.h"
#include "zr_vm_core/reflection.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_library/common_state.h"
#include "zr_vm_library/file.h"
#include "zr_vm_library/native_binding.h"
#include "zr_vm_library/native_registry.h"
#include "zr_vm_library/project.h"
#include "zr_vm_parser/compiler.h"

#if defined(ZR_VM_CLI_HAS_DEBUG_AGENT)
#include "zr_vm_lib_network/network.h"
#endif

#if defined(ZR_VM_CLI_HAS_DEBUG_AGENT)
#include "zr_vm_lib_debug/coverage.h"
#include "zr_vm_lib_debug/debug.h"
#include "zr_vm_lib_debug/profile.h"
#endif

typedef struct ZrCliExecuteRequest {
    SZrFunction *function;
    TZrStackValuePointer resultBase;
    TZrBool callCompleted;
} ZrCliExecuteRequest;

/* 启动跟踪由环境变量一次性选定，避免每次 VM 入口调用都查询进程环境。 */
static TZrBool zr_cli_runtime_trace_enabled(void) {
    static TZrBool initialized = ZR_FALSE;
    static TZrBool enabled = ZR_FALSE;

    if (!initialized) {
        const TZrChar *flag = getenv("ZR_VM_TRACE_PROJECT_STARTUP");
        enabled = (flag != ZR_NULL && flag[0] != '\0') ? ZR_TRUE : ZR_FALSE;
        initialized = ZR_TRUE;
    }

    return enabled;
}

static void zr_cli_runtime_trace(const TZrChar *format, ...) {
    va_list arguments;

    if (!zr_cli_runtime_trace_enabled() || format == ZR_NULL) {
        return;
    }

    va_start(arguments, format);
    fprintf(stderr, "[zr-cli-runtime] ");
    vfprintf(stderr, format, arguments);
    fprintf(stderr, "\n");
    fflush(stderr);
    va_end(arguments);
}

#if defined(ZR_VM_CLI_HAS_DEBUG_AGENT)
#define ZR_CLI_PROFILE_SAMPLE_PERIOD 1u

static void zr_cli_runtime_stop_profile(ZrDebugProfile *profile, TZrBool *profileStarted) {
    if (profile != ZR_NULL && profileStarted != ZR_NULL && *profileStarted) {
        ZrDebug_Profile_Stop(profile);
        ZrDebug_Profile_Destroy(profile);
        *profileStarted = ZR_FALSE;
    }
}

static void zr_cli_runtime_stop_coverage(ZrDebugCoverage *coverage, TZrBool *coverageStarted) {
    if (coverage != ZR_NULL && coverageStarted != ZR_NULL && *coverageStarted) {
        ZrDebug_Coverage_Stop(coverage);
        ZrDebug_Coverage_Destroy(coverage);
        *coverageStarted = ZR_FALSE;
    }
}

static TZrBool zr_cli_runtime_start_coverage(SZrState *state,
                                             const SZrCliCommand *command,
                                             ZrDebugCoverage *coverage,
                                             TZrBool *coverageStarted,
                                             SZrFunction *entryFunction) {
    if (command == ZR_NULL || !command->coverageEnabled) {
        return ZR_TRUE;
    }
    if (state == ZR_NULL || coverage == ZR_NULL || coverageStarted == ZR_NULL || entryFunction == ZR_NULL) {
        return ZR_FALSE;
    }
    if (*coverageStarted) {
        return ZR_TRUE;
    }

    if (!ZrDebug_Coverage_RegisterFunctionTree(coverage, entryFunction) ||
        !ZrDebug_Coverage_Start(coverage, state)) {
        ZrCore_Log_Error(state, "failed to start coverage\n");
        ZrDebug_Coverage_Destroy(coverage);
        return ZR_FALSE;
    }

    *coverageStarted = ZR_TRUE;
    return ZR_TRUE;
}

static TZrBool zr_cli_runtime_write_profile_report(SZrState *state,
                                                   const SZrCliCommand *command,
                                                   const ZrDebugProfile *profile) {
    FILE *output = stdout;
    TZrBool closeOutput = ZR_FALSE;
    TZrSize index;

    if (command == ZR_NULL || profile == ZR_NULL) {
        return ZR_FALSE;
    }

    if (command->profileOutputPath != ZR_NULL && command->profileOutputPath[0] != '\0') {
        output = fopen(command->profileOutputPath, "w");
        if (output == ZR_NULL) {
            ZrCore_Log_Error(state, "failed to open profile output: %s\n", command->profileOutputPath);
            return ZR_FALSE;
        }
        closeOutput = ZR_TRUE;
    }

    fprintf(output, "ZR_PROFILE deterministic\n");
    fprintf(output, "calls returns total_ns self_ns function source\n");
    for (index = 0u; index < ZrDebug_Profile_GetEntryCount(profile); index++) {
        const ZrDebugProfileEntry *entry = ZrDebug_Profile_GetEntry(profile, index);
        if (entry == ZR_NULL) {
            continue;
        }
        fprintf(output,
                "%llu %llu %llu %llu %s %s\n",
                (unsigned long long)entry->call_count,
                (unsigned long long)entry->return_count,
                (unsigned long long)entry->total_time_ns,
                (unsigned long long)entry->self_time_ns,
                entry->name,
                entry->source);
    }

    if (ZrDebug_Profile_GetSampleCount(profile) > 0u) {
        fprintf(output,
                "ZR_PROFILE samples period=%u total=%llu\n",
                (unsigned)ZR_CLI_PROFILE_SAMPLE_PERIOD,
                (unsigned long long)ZrDebug_Profile_GetTotalSampleCount(profile));
        fprintf(output, "samples line function source\n");
        for (index = 0u; index < ZrDebug_Profile_GetSampleCount(profile); index++) {
            const ZrDebugProfileSample *sample = ZrDebug_Profile_GetSample(profile, index);
            if (sample == ZR_NULL) {
                continue;
            }
            fprintf(output,
                    "%llu %llu %s %s\n",
                    (unsigned long long)sample->sample_count,
                    (unsigned long long)sample->line,
                    sample->name,
                    sample->source);
        }
    }

    /* BUG: fprintf/fclose/fflush 的失败未传给调用方；输出设备写满时 --profile 仍报告执行成功。 */
    if (closeOutput) {
        fclose(output);
    } else {
        fflush(output);
    }
    return ZR_TRUE;
}

static TZrBool zr_cli_runtime_write_coverage_report(SZrState *state,
                                                    const SZrCliCommand *command,
                                                    const ZrDebugCoverage *coverage) {
    FILE *output = stdout;
    TZrBool closeOutput = ZR_FALSE;
    TZrSize index;

    if (command == ZR_NULL || coverage == ZR_NULL) {
        return ZR_FALSE;
    }

    if (command->coverageOutputPath != ZR_NULL && command->coverageOutputPath[0] != '\0') {
        output = fopen(command->coverageOutputPath, "w");
        if (output == ZR_NULL) {
            ZrCore_Log_Error(state, "failed to open coverage output: %s\n", command->coverageOutputPath);
            return ZR_FALSE;
        }
        closeOutput = ZR_TRUE;
    }

    fprintf(output, "ZR_COVERAGE lines\n");
    fprintf(output, "source line executable executed function\n");
    for (index = 0u; index < ZrDebug_Coverage_GetLineCount(coverage); index++) {
        const ZrDebugCoverageLine *line = ZrDebug_Coverage_GetLine(coverage, index);
        if (line == ZR_NULL) {
            continue;
        }
        fprintf(output,
                "%s %u %u %u %s\n",
                line->source[0] != '\0' ? line->source : "<unknown>",
                (unsigned)line->line,
                line->executable ? 1u : 0u,
                line->executed ? 1u : 0u,
                line->name);
    }

    /* BUG: 写入或关闭失败未检查；--coverage-output 的文件可能不完整却返回成功。 */
    if (closeOutput) {
        fclose(output);
    } else {
        fflush(output);
    }
    return ZR_TRUE;
}
#else
#define zr_cli_runtime_stop_profile(profile, profileStarted) ((void)0)
#define zr_cli_runtime_stop_coverage(coverage, coverageStarted) ((void)0)
#define zr_cli_runtime_start_coverage(state, command, coverage, coverageStarted, entryFunction) ZR_TRUE
#endif

static TZrBool zr_cli_runtime_dump_bytecode(SZrState *state,
                                            const SZrCliCommand *command,
                                            SZrFunction *entryFunction) {
    FILE *output;

    if (command == ZR_NULL || !command->dumpBytecodeEnabled) {
        return ZR_TRUE;
    }
    if (entryFunction == ZR_NULL ||
        command->dumpBytecodeOutputPath == ZR_NULL ||
        command->dumpBytecodeOutputPath[0] == '\0') {
        ZrCore_Log_Error(state, "dump bytecode requires an output path and loaded entry function\n");
        return ZR_FALSE;
    }

    output = fopen(command->dumpBytecodeOutputPath, "w");
    if (output == ZR_NULL) {
        ZrCore_Log_Error(state, "failed to open bytecode dump output: %s\n", command->dumpBytecodeOutputPath);
        return ZR_FALSE;
    }

    /* TODO: DisassembleFunction 与 fclose 的写入错误没有反馈到 CLI；
     * 需核查调试转储是否必须对短写入返回失败，并补输出设备故障测试。 */
    ZrCore_Debug_DisassembleFunction(state, entryFunction, output);
    fclose(output);
    return ZR_TRUE;
}

static TZrBool zr_cli_runtime_write_heap_summary_report(SZrState *state,
                                                        const SZrCliCommand *command,
                                                        TZrBool writeStdout,
                                                        TZrBool writeFile) {
    FILE *output;

    if (command == ZR_NULL || !command->heapSummaryEnabled) {
        return ZR_TRUE;
    }

    if (command->heapSummaryOutputPath != ZR_NULL && command->heapSummaryOutputPath[0] != '\0') {
        if (!writeFile) {
            return ZR_TRUE;
        }

        output = fopen(command->heapSummaryOutputPath, "w");
        if (output == ZR_NULL) {
            ZrCore_Log_Error(state, "failed to open heap summary output: %s\n", command->heapSummaryOutputPath);
            return ZR_FALSE;
        }
        /* BUG: HeapSummary 为 void 且内部 fprintf 不报告失败；这里及 stdout 分支又忽略
         * fclose/fflush，输出设备写满时仍返回 true，文件报告可能不完整。 */
        ZrCore_Debug_HeapSummary(state, output);
        fclose(output);
        return ZR_TRUE;
    }

    if (!writeStdout) {
        return ZR_TRUE;
    }

    ZrCore_Debug_HeapSummary(state, stdout);
    fflush(stdout);
    return ZR_TRUE;
}

static void zr_cli_runtime_execute_body(SZrState *state, TZrPtr arguments) {
    ZrCliExecuteRequest *request = (ZrCliExecuteRequest *) arguments;
    TZrStackValuePointer base;
    SZrFunctionStackAnchor anchor;
    SZrTypeValue *closureValue;

    if (state == ZR_NULL || request == ZR_NULL || request->function == ZR_NULL) {
        return;
    }

    zr_cli_runtime_trace("execute body start function=%p stackTop=%p stackSize=%llu",
                         (void *)request->function,
                         (void *)state->stackTop.valuePointer,
                         (unsigned long long)request->function->stackSize);
    base = state->stackTop.valuePointer;
    /* VM 栈扩容会搬移 slot；anchor 保证解释器返回位置可在调用结束后重新定位。 */
    base = ZrCore_Function_CheckStackAndAnchor(state, request->function->stackSize + 1, base, base, &anchor);
    zr_cli_runtime_trace("execute body anchored base=%p stackTop=%p",
                         (void *)base,
                         (void *)state->stackTop.valuePointer);

    ZrCore_Closure_PushToStack(state, request->function, ZR_NULL, base, state->stackTop.valuePointer);
    closureValue = ZrCore_Stack_GetValue(state->stackTop.valuePointer);
    if (closureValue == ZR_NULL || closureValue->value.object == ZR_NULL) {
        zr_cli_runtime_trace("execute body closure push failed slot=%p",
                             (void *)state->stackTop.valuePointer);
        return;
    }
    zr_cli_runtime_trace("execute body closure slot=%p object=%p rawType=%d",
                         (void *)state->stackTop.valuePointer,
                         (void *)closureValue->value.object,
                         (int)closureValue->value.object->type);
    closureValue->type = ZR_VALUE_TYPE_CLOSURE;
    closureValue->isGarbageCollectable = ZR_TRUE;
    closureValue->isNative = ZR_FALSE;
    state->stackTop.valuePointer++;

    zr_cli_runtime_trace("execute body call start slot=%p stackTop=%p",
                         (void *)(state->stackTop.valuePointer - 1),
                         (void *)state->stackTop.valuePointer);
    request->resultBase = ZrCore_Function_CallAndRestoreAnchor(state, &anchor, 1);
    zr_cli_runtime_trace("execute body call done resultBase=%p threadStatus=%d",
                         (void *)request->resultBase,
                         (int)state->threadStatus);
    request->callCompleted = (TZrBool) (state->threadStatus == ZR_THREAD_STATUS_FINE);
}

static TZrBool zr_cli_runtime_capture_failure(SZrState *state, EZrThreadStatus status) {
    EZrThreadStatus effectiveStatus;

    if (state == ZR_NULL) {
        return ZR_FALSE;
    }

    effectiveStatus = status;
    if (effectiveStatus == ZR_THREAD_STATUS_FINE && state->threadStatus != ZR_THREAD_STATUS_FINE) {
        effectiveStatus = state->threadStatus;
    }
    if (effectiveStatus == ZR_THREAD_STATUS_FINE) {
        effectiveStatus = ZR_THREAD_STATUS_RUNTIME_ERROR;
    }

    /* capture 路径保留异常给调试器/宿主查看，最后才由 handle_failure 输出并清线程状态。 */
    if (!state->hasCurrentException) {
        (void)ZrCore_Exception_NormalizeStatus(state, effectiveStatus);
    }
    state->threadStatus = effectiveStatus;
    return ZR_FALSE;
}

static TZrBool zr_cli_runtime_handle_failure(SZrState *state, EZrThreadStatus status) {
    if (state == ZR_NULL) {
        return ZR_FALSE;
    }

    if (state->hasCurrentException) {
        ZrCore_Exception_LogUnhandled(state, &state->currentException);
        ZrCore_State_ResetThread(state, state->currentExceptionStatus);
        return ZR_FALSE;
    }

    const char *reason = status == ZR_THREAD_STATUS_MEMORY_ERROR ? "memory allocation failed" :
            status == ZR_THREAD_STATUS_EXECUTION_TERMINATED ? "execution terminated" :
            status == ZR_THREAD_STATUS_EXCEPTION_ERROR ? "exception handling failed" :
            status == ZR_THREAD_STATUS_YIELD ? "entry yielded without a result" : "runtime error";
    ZrCore_Log_Error(state, "project execution failed: %s\n", reason);
    ZrCore_State_ResetThread(state, status);
    return ZR_FALSE;
}

static const TZrChar *zr_cli_runtime_mode_name(EZrCliExecutionMode executionMode) {
    switch (executionMode) {
        case ZR_CLI_EXECUTION_MODE_BINARY:
            return "binary";
        case ZR_CLI_EXECUTION_MODE_INTERP:
        default:
            return "interp";
    }
}

static void zr_cli_runtime_emit_executed_via(SZrState *state,
                                             const SZrCliCommand *command,
                                             const TZrChar *executedVia) {
    if (command != ZR_NULL && command->emitExecutedVia && executedVia != ZR_NULL) {
        ZrCore_Log_Metaf(state, "executed_via=%s\n", executedVia);
    }
}

static TZrBool zr_cli_runtime_resolve_effective_entry_module(const SZrCliCommand *command,
                                                             const SZrCliProjectContext *project,
                                                             TZrChar *normalizedBuffer,
                                                             TZrSize normalizedBufferSize,
                                                             const TZrChar **outEffectiveEntryModule,
                                                             const TZrChar **outEntryIdentifier) {
    TZrChar moduleBuffer[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrSize index;

    if (command == ZR_NULL || project == ZR_NULL || normalizedBuffer == ZR_NULL || normalizedBufferSize == 0 ||
        outEffectiveEntryModule == ZR_NULL || outEntryIdentifier == ZR_NULL) {
        return ZR_FALSE;
    }

    /* run-module 的用户标识和加载路径不同：前者进入 process.arguments，后者须归一化为模块路径。 */
    if (command->mode != ZR_CLI_MODE_RUN_PROJECT_MODULE) {
        *outEffectiveEntryModule = project->entryModule;
        *outEntryIdentifier = command->projectPath;
        return ZR_TRUE;
    }

    if (command->moduleName == ZR_NULL) {
        return ZR_FALSE;
    }

    for (index = 0; command->moduleName[index] != '\0' && index + 1 < sizeof(moduleBuffer); index++) {
        moduleBuffer[index] = command->moduleName[index] == '.' ? '/' : command->moduleName[index];
    }
    moduleBuffer[index] = '\0';
    if (command->moduleName[index] != '\0') {
        return ZR_FALSE;
    }

    if (!ZrCli_Project_NormalizeModuleName(moduleBuffer, normalizedBuffer, normalizedBufferSize)) {
        return ZR_FALSE;
    }

    *outEffectiveEntryModule = normalizedBuffer;
    *outEntryIdentifier = command->moduleName;
    return ZR_TRUE;
}

TZrBool ZrCli_Runtime_InjectProcessArguments(SZrState *state,
                                             const TZrChar *entryIdentifier,
                                             const TZrChar *const *programArgs,
                                             TZrSize programArgCount) {
    static const TZrChar processModuleName[] = "zr.system.process";
    static const TZrChar argumentsExportName[] = "arguments";
    SZrString *processModuleString;
    SZrObjectModule *processModule;
    SZrString *argumentsName;
    SZrObject *argumentsArray;
    SZrTypeValue argumentsValue;
    TZrBool ignoredArray = ZR_FALSE;
    TZrSize index;

    if (state == ZR_NULL || entryIdentifier == ZR_NULL) {
        return ZR_FALSE;
    }

    processModuleString = ZrCore_String_CreateFromNative(state, processModuleName);
    if (processModuleString == ZR_NULL) {
        return ZR_FALSE;
    }

    processModule = ZrCore_Module_ImportByPath(state, processModuleString);
    if (processModule == ZR_NULL) {
        return ZR_FALSE;
    }

    argumentsArray = ZrLib_Array_New(state);
    if (argumentsArray == ZR_NULL) {
        return ZR_FALSE;
    }

    /* 构建字符串参数可触发 GC；数组在发布为模块 export 前必须保持可达。 */
    /* TODO: IgnoreObject 可因根注册表扩容失败返回 false；核对后续字符串分配触发 GC 时
     * argumentsArray 是否仍有其他根，当前路径继续使用该裸指针。见 gc/gc.c。 */
    ignoredArray = ZrCore_GarbageCollector_IgnoreObject(state, ZR_CAST_RAW_OBJECT_AS_SUPER(argumentsArray));
    /* BUG: SetString 无返回值且分配失败时不写 argumentsValue；随后 PushValue 可读取未初始化值。 */
    ZrLib_Value_SetString(state, &argumentsValue, entryIdentifier);
    if (!ZrLib_Array_PushValue(state, argumentsArray, &argumentsValue)) {
        if (ignoredArray) {
            ZrCore_GarbageCollector_UnignoreObject(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(argumentsArray));
        }
        return ZR_FALSE;
    }

    for (index = 0; index < programArgCount; index++) {
        if (programArgs == ZR_NULL || programArgs[index] == ZR_NULL) {
            continue;
        }

        /* BUG: 参数字符串分配失败会保留上一次 argumentsValue，随后 PushValue 仍以旧值为输入。 */
        ZrLib_Value_SetString(state, &argumentsValue, programArgs[index]);
        if (!ZrLib_Array_PushValue(state, argumentsArray, &argumentsValue)) {
            if (ignoredArray) {
                ZrCore_GarbageCollector_UnignoreObject(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(argumentsArray));
            }
            return ZR_FALSE;
        }
    }

    argumentsName = ZrCore_String_CreateFromNative(state, argumentsExportName);
    if (argumentsName == ZR_NULL) {
        if (ignoredArray) {
            ZrCore_GarbageCollector_UnignoreObject(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(argumentsArray));
        }
        return ZR_FALSE;
    }

    ZrLib_Value_SetObject(state, &argumentsValue, argumentsArray, ZR_VALUE_TYPE_ARRAY);
    ZrCore_Module_AddPubExport(state, processModule, argumentsName, &argumentsValue);
    if (ignoredArray) {
        ZrCore_GarbageCollector_UnignoreObject(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(argumentsArray));
    }
    return ZR_TRUE;
}

#if defined(ZR_VM_CLI_HAS_DEBUG_AGENT)
static void zr_cli_runtime_emit_debug_endpoint(SZrState *state,
                                               const SZrCliCommand *command,
                                               ZrDebugAgent *agent,
                                               const TZrChar *authToken) {
    TZrChar endpoint[ZR_NETWORK_ENDPOINT_TEXT_CAPACITY];

    if (command == ZR_NULL || !command->debugPrintEndpoint || agent == ZR_NULL || authToken == ZR_NULL) {
        return;
    }

    if (ZrDebug_AgentGetEndpoint(agent, endpoint, sizeof(endpoint))) {
        /* stdout is the private launcher handshake pipe; the extension redacts this complete line. */
        ZrCore_Log_Metaf(state, "debug_endpoint=%s debug_token=%s\n", endpoint, authToken);
    }
}
#endif

static TZrBool zr_cli_runtime_execute_function(SZrState *state, SZrFunction *function, SZrTypeValue *result) {
    ZrCliExecuteRequest request;
    EZrThreadStatus status;

    if (state == ZR_NULL || function == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    memset(&request, 0, sizeof(request));
    ZrCore_Value_ResetAsNull(result);
    request.function = function;
    state->threadStatus = ZR_THREAD_STATUS_FINE;
    zr_cli_runtime_trace("execute function enter function=%p", (void *)function);
    status = ZrCore_Exception_TryRun(state, zr_cli_runtime_execute_body, &request);
    zr_cli_runtime_trace("execute function tryrun status=%d requestResult=%p callCompleted=%d threadStatus=%d",
                         (int)status,
                         (void *)request.resultBase,
                         (int)request.callCompleted,
                         (int)state->threadStatus);
    if (status != ZR_THREAD_STATUS_FINE) {
        return zr_cli_runtime_capture_failure(state, status);
    }

    if (!request.callCompleted || request.resultBase == ZR_NULL) {
        return zr_cli_runtime_capture_failure(state, state->threadStatus);
    }

    ZrCore_Value_Copy(state, result, ZrCore_Stack_GetValue(request.resultBase));
    return ZR_TRUE;
}

static TZrBool zr_cli_runtime_print_result(SZrState *state, SZrTypeValue *result) {
    SZrString *resultString;

    if (state == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    resultString = ZrCore_Value_ConvertToString(state, result);
    if (resultString == ZR_NULL) {
        ZrCore_Log_Error(state, "failed to stringify project result\n");
        return ZR_FALSE;
    }

    ZrCore_Log_Resultf(state, "%s\n", ZrCore_String_GetNativeString(resultString));
    return ZR_TRUE;
}

static void zr_cli_runtime_prepare_entry_module(SZrState *state,
                                                SZrFunction *entryFunction,
                                                const TZrChar *loadedEntryPath) {
    SZrObjectModule *projectModule;
    SZrString *modulePath;
    TZrUInt64 pathHash;

    if (state == ZR_NULL || entryFunction == ZR_NULL || loadedEntryPath == ZR_NULL || loadedEntryPath[0] == '\0') {
        return;
    }

    /* 直接加载入口的路径也要补建模块元数据与 prototype，供脚本反射和 import 观察。 */
    projectModule = ZrCore_Module_Create(state);
    if (projectModule == ZR_NULL) {
        return;
    }

    modulePath = ZrCore_String_CreateFromNative(state, (TZrNativeString)loadedEntryPath);
    pathHash = ZrCore_Module_CalculatePathHash(state, modulePath);
    ZrCore_Module_SetInfo(state, projectModule, ZR_NULL, pathHash, modulePath);
    ZrCore_Reflection_AttachModuleRuntimeMetadata(state, projectModule, entryFunction);
    ZrCore_Module_CreatePrototypesFromConstants(state, projectModule, entryFunction);
}

static TZrBool zr_cli_runtime_prepare_and_execute_entry(SZrState *state,
                                                        SZrFunction *entryFunction,
                                                        const TZrChar *loadedEntryPath,
                                                        SZrTypeValue *result) {
    TZrBool ignoredFunction = ZR_FALSE;
    TZrBool success;

    if (state == ZR_NULL || entryFunction == ZR_NULL || result == ZR_NULL) {
        return ZR_FALSE;
    }

    ignoredFunction = ZrCore_GarbageCollector_IgnoreObject(state, ZR_CAST_RAW_OBJECT_AS_SUPER(entryFunction));
    zr_cli_runtime_trace("prepare entry module start function=%p path='%s'",
                         (void *)entryFunction,
                         loadedEntryPath);
    zr_cli_runtime_prepare_entry_module(state, entryFunction, loadedEntryPath);
    zr_cli_runtime_trace("prepare entry module done function=%p", (void *)entryFunction);
    success = zr_cli_runtime_execute_function(state, entryFunction, result);
    zr_cli_runtime_trace("prepare and execute done success=%d threadStatus=%d",
                         (int)success,
                         (int)(state != ZR_NULL ? state->threadStatus : ZR_THREAD_STATUS_INVALID));
    if (ignoredFunction) {
        ZrCore_GarbageCollector_UnignoreObject(state->global, ZR_CAST_RAW_OBJECT_AS_SUPER(entryFunction));
    }
    ZrCore_Function_ReleaseHostRoot(state, entryFunction);
    return success;
}

static SZrIoSource *zr_cli_runtime_read_binary_source(SZrState *state, const TZrChar *path, TZrBool hasSource) {
    SZrIo io;
    SZrIoSource *source;
    if (!ZrCli_Project_OpenFileIo(state, path, ZR_TRUE, &io)) return ZR_NULL;
    source = hasSource ? ZrCore_Io_TryReadCachedSource(&io) : ZrCore_Io_ReadSourceNew(&io);
    if (io.close != ZR_NULL) io.close(state, io.customData);
    return source;
}

/* CLI compilation records the source content hash in the module header. File
 * timestamps cannot detect edits that preserve mtimes or copied artifacts. */
static TZrBool zr_cli_runtime_binary_matches_source(const SZrIoSource *binary,
                                                    const TZrChar *sourcePath) {
    TZrChar *text = ZR_NULL;
    TZrSize length = 0;
    TZrChar hash[ZR_CLI_SOURCE_HASH_HEX_LENGTH];
    const TZrChar *encodedHash;
    if (binary->modulesLength != 1u || binary->modules[0].md5 == ZR_NULL ||
        !ZrCli_Project_ReadTextFile(sourcePath, &text, &length)) return ZR_FALSE;
    ZrCli_Project_HashToHex(ZrCli_Project_StableHashBytes((const TZrByte *)text, length), hash, sizeof(hash));
    free(text);
    encodedHash = ZrCore_String_GetNativeString(binary->modules[0].md5);
    return (TZrBool)(encodedHash != ZR_NULL && strcmp(encodedHash, hash) == 0);
}

static TZrBool zr_cli_runtime_load_entry_function(SZrState *state,
                                                  const SZrCliProjectContext *project,
                                                  const TZrChar *entryModule,
                                                  TZrBool preferBinary,
                                                  SZrFunction **outFunction,
                                                  TZrBool *outLoadedBinary,
                                                  TZrChar *loadedPathBuffer,
                                                  TZrSize loadedPathBufferSize) {
    TZrChar entryBinaryPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar entrySourcePath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrBool hasSource;

    if (state == ZR_NULL || project == ZR_NULL || outFunction == ZR_NULL || outLoadedBinary == ZR_NULL) {
        return ZR_FALSE;
    }

    *outFunction = ZR_NULL;
    *outLoadedBinary = ZR_FALSE;
    if (!ZrCli_Project_ResolveBinaryPath(project, entryModule, entryBinaryPath, sizeof(entryBinaryPath)) ||
        !ZrCli_Project_ResolveSourcePath(project, entryModule, entrySourcePath, sizeof(entrySourcePath))) return ZR_FALSE;
    hasSource = (TZrBool)(ZrLibrary_File_Exist(entrySourcePath) == ZR_LIBRARY_FILE_IS_FILE);

    /* Prefer current bytecode; missing or stale artifacts fall back to source. */
    if (preferBinary && ZrLibrary_File_Exist(entryBinaryPath) == ZR_LIBRARY_FILE_IS_FILE) {
        ZrCore_GlobalState_ClearModuleLoadDiagnostic(state->global);
        SZrIoSource *ioSource = zr_cli_runtime_read_binary_source(state, entryBinaryPath, hasSource);
        if (ioSource != ZR_NULL) {
            if (!hasSource || zr_cli_runtime_binary_matches_source(ioSource, entrySourcePath)) {
                *outFunction = ZrCore_Io_LoadEntryFunctionToRuntime(state, ioSource);
            }
            ZrCore_Io_ReadSourceFree(state->global, ioSource);
        }
        if (*outFunction != ZR_NULL) {
            *outLoadedBinary = ZR_TRUE;
            if (loadedPathBuffer != ZR_NULL && loadedPathBufferSize > 0) {
                snprintf(loadedPathBuffer, loadedPathBufferSize, "%s", entryBinaryPath);
            }
            return ZR_TRUE;
        }
        if (!hasSource) {
            const char *reason = ZrCore_GlobalState_GetModuleLoadDiagnostic(state->global);
            ZrCore_Log_Error(state, "cannot load bytecode '%s': %s\n", entryBinaryPath,
                             reason ? reason : "unreadable or invalid; no source available");
            return ZR_FALSE;
        }
        zr_cli_runtime_trace("bytecode miss: %s", entryBinaryPath);
    }

    if (hasSource) {
        TZrChar *source = ZR_NULL;
        TZrSize sourceLength = 0;
        SZrString *sourceName;

        if (!ZrCli_Project_ReadTextFile(entrySourcePath, &source, &sourceLength)) {
            return ZR_FALSE;
        }

        sourceName = ZrCore_String_CreateFromNative(state, entrySourcePath);
        *outFunction = state->global->compileSource(state, source, sourceLength, sourceName);
        free(source);
        if (*outFunction != ZR_NULL && loadedPathBuffer != ZR_NULL && loadedPathBufferSize > 0) {
            snprintf(loadedPathBuffer, loadedPathBufferSize, "%s", entrySourcePath);
        }
        return *outFunction != ZR_NULL;
    }

    return ZR_FALSE;
}

static TZrBool zr_cli_runtime_source_first_loader(SZrState *state, TZrNativeString path, TZrNativeString md5, SZrIo *io) {
    SZrCliProjectContext project;
    SZrLibrary_Project *libraryProject;
    TZrChar resolvedPath[ZR_LIBRARY_MAX_PATH_LENGTH];

    ZR_UNUSED_PARAMETER(md5);

    if (state == ZR_NULL || state->global == ZR_NULL || state->global->userData == ZR_NULL || path == ZR_NULL ||
        io == ZR_NULL) {
        return ZR_FALSE;
    }

    libraryProject = (SZrLibrary_Project *) state->global->userData;
    if (!ZrCli_ProjectContext_FromGlobal(&project,
                                         state->global,
                                         ZrCore_String_GetNativeString(libraryProject->file))) {
        return ZR_FALSE;
    }

    /* 安装到 global->sourceLoader 后供 import 回调使用；项目内部源文件优先于同名二进制。 */
    if (ZrCli_Project_ResolveSourcePath(&project, path, resolvedPath, sizeof(resolvedPath)) &&
        ZrLibrary_File_Exist(resolvedPath) == ZR_LIBRARY_FILE_IS_FILE) {
        return ZrCli_Project_OpenFileIo(state, resolvedPath, ZR_FALSE, io);
    }

    if (ZrCli_Project_ResolveBinaryPath(&project, path, resolvedPath, sizeof(resolvedPath)) &&
        ZrLibrary_File_Exist(resolvedPath) == ZR_LIBRARY_FILE_IS_FILE) {
        return ZrCli_Project_OpenFileIo(state, resolvedPath, ZR_TRUE, io);
    }

    if (ZrLibrary_Project_SourceLoadImplementation(state, path, md5, io)) {
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static TZrBool zr_cli_runtime_binary_first_loader(SZrState *state, TZrNativeString path, TZrNativeString md5, SZrIo *io) {
    SZrCliProjectContext project;
    SZrLibrary_Project *libraryProject;
    TZrChar sourcePath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar binaryPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrBool hasSource;

    ZR_UNUSED_PARAMETER(md5);

    if (state == ZR_NULL || state->global == ZR_NULL || state->global->userData == ZR_NULL || path == ZR_NULL ||
        io == ZR_NULL) {
        return ZR_FALSE;
    }

    libraryProject = (SZrLibrary_Project *) state->global->userData;
    if (!ZrCli_ProjectContext_FromGlobal(&project,
                                         state->global,
                                         ZrCore_String_GetNativeString(libraryProject->file))) {
        return ZR_FALSE;
    }

    hasSource = (TZrBool)(ZrCli_Project_ResolveSourcePath(&project, path, sourcePath, sizeof(sourcePath)) &&
            ZrLibrary_File_Exist(sourcePath) == ZR_LIBRARY_FILE_IS_FILE);
    if (ZrCli_Project_ResolveBinaryPath(&project, path, binaryPath, sizeof(binaryPath)) &&
        ZrLibrary_File_Exist(binaryPath) == ZR_LIBRARY_FILE_IS_FILE) {
        if (ZrCli_Project_OpenFileIo(state, binaryPath, ZR_TRUE, io)) {
            if (!hasSource) return ZR_TRUE;
            /* Validate and reuse the same open file: a concurrent rename must not
             * swap different bytes in between validation and import. */
            SZrLibrary_File_Reader *reader = (SZrLibrary_File_Reader *)io->customData;
            SZrIoSource *binary = ZrCore_Io_TryReadCachedSource(io);
            TZrBool current = binary != ZR_NULL && zr_cli_runtime_binary_matches_source(binary, sourcePath);
            ZrCore_Io_ReadSourceFree(state->global, binary);
            if (current && fseek(reader->file, 0, SEEK_SET) == 0) {
                ZrCore_Io_Init(state, io, ZrLibrary_File_SourceReadImplementation,
                               ZrLibrary_File_SourceCloseImplementation, reader);
                io->isBinary = ZR_TRUE;
                return ZR_TRUE;
            }
            io->close(state, reader);
        }
        if (hasSource) zr_cli_runtime_trace("bytecode miss: %s", binaryPath);
    }

    if (hasSource) {
        return ZrCli_Project_OpenFileIo(state, sourcePath, ZR_FALSE, io);
    }

    if (ZrLibrary_Project_SourceLoadImplementation(state, path, md5, io)) {
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static void zr_cli_runtime_reset_capture(SZrCliRunCapture *capture) {
    if (capture == ZR_NULL) {
        return;
    }

    capture->global = ZR_NULL;
    ZrCore_Value_ResetAsNull(&capture->result);
    capture->executedVia[0] = '\0';
}

static void zr_cli_runtime_reset_prepared_project(SZrCliPreparedProjectRuntime *prepared) {
    if (prepared == ZR_NULL) {
        return;
    }

    memset(prepared, 0, sizeof(*prepared));
}

void ZrCli_Runtime_PreparedProject_Free(SZrCliPreparedProjectRuntime *prepared) {
    if (prepared == ZR_NULL) {
        return;
    }

    if (prepared->global != ZR_NULL) {
        ZrLibrary_CommonState_CommonGlobalState_Free(prepared->global);
    }

    zr_cli_runtime_reset_prepared_project(prepared);
}

void ZrCli_Runtime_RunCapture_Free(SZrCliRunCapture *capture) {
    if (capture == ZR_NULL) {
        return;
    }

    if (capture->global != ZR_NULL) {
        ZrLibrary_CommonState_CommonGlobalState_Free(capture->global);
    }

    zr_cli_runtime_reset_capture(capture);
}

TZrBool ZrCli_Runtime_PrepareProjectExecutionWithBootstrap(const SZrCliCommand *command,
                                                           SZrCliPreparedProjectRuntime *outPrepared,
                                                           FZrCliProjectGlobalBootstrap bootstrap,
                                                           TZrPtr userData) {
    TZrChar normalizedEntryModule[ZR_LIBRARY_MAX_PATH_LENGTH];
    const TZrChar *effectiveEntryModule = ZR_NULL;
    const TZrChar *entryIdentifier = ZR_NULL;
    SZrState *state;

    if (outPrepared == ZR_NULL || command == ZR_NULL || command->projectPath == ZR_NULL) {
        ZrCore_Log_Error(ZR_NULL, "run mode requires a project path\n");
        return ZR_FALSE;
    }
    zr_cli_runtime_reset_prepared_project(outPrepared);

    zr_cli_runtime_trace("create project global '%s'", command->projectPath);
    outPrepared->global = ZrCli_Project_CreateProjectGlobalWithAllocator(command->projectPath, command->allocator, command->allocatorContext);
    zr_cli_runtime_trace("global=%p", (void *)outPrepared->global);
    if (outPrepared->global == ZR_NULL) {
        char detail[ZR_CLI_ERROR_BUFFER_LENGTH];
        if (strlen(command->projectPath) >= 3 && strcmp(command->projectPath + strlen(command->projectPath) - 3, ".zr") == 0)
            snprintf(detail, sizeof(detail), "cannot initialize source project for %s", command->projectPath);
        else ZrLibrary_CommonState_DescribeLoadFailure(command->projectPath, detail, sizeof(detail));
        ZrCore_Log_Error(ZR_NULL, "failed to load project: %s\n", detail);
        return ZR_FALSE;
    }

    if (command->jitMode && !command->debugEnabled && !command->coverageEnabled && !command->profileEnabled) {
#if ZR_CLI_HAS_JIT
        SZrJitOptions options = ZrJit_DefaultOptions();
        options.mode = command->jitMode;
        if (!ZrJit_Configure(outPrepared->global, &options))
#endif
            fprintf(stderr, "JIT unavailable on this build or target, using ExecBC\n");
    }
    zr_cli_runtime_trace("register standard modules");
    if (!ZrCli_Project_RegisterStandardModulesWithBootstrap(outPrepared->global, bootstrap, userData)) {
        ZrCore_Log_Error(outPrepared->global->mainThreadState, "failed to register standard modules\n");
        ZrCli_Runtime_PreparedProject_Free(outPrepared);
        return ZR_FALSE;
    }

#ifdef ZR_CLI_STANDALONE_RUN
    ZrCli_StartupProbe_Attach(outPrepared->global);
    const char *disabled = getenv("ZR_VM_NO_CACHE");
    if (!bootstrap && !command->noCache && !(disabled && !strcmp(disabled,"1")) &&
        command->executionMode == ZR_CLI_EXECUTION_MODE_INTERP && !command->debugEnabled &&
        !command->coverageEnabled && !command->profileEnabled && !command->dumpBytecodeEnabled)
        ZrCli_CacheAttach(outPrepared->global);
#endif
    state = outPrepared->global->mainThreadState;
    zr_cli_runtime_trace("state=%p", (void *)state);
    if (!ZrCli_ProjectContext_FromGlobal(&outPrepared->project, outPrepared->global, command->projectPath)) {
        ZrCore_Log_Error(state, "failed to resolve project context: %s\n", command->projectPath);
        ZrCli_Runtime_PreparedProject_Free(outPrepared);
        return ZR_FALSE;
    }
    zr_cli_runtime_trace("project context entry='%s'", outPrepared->project.entryModule);

    if (!zr_cli_runtime_resolve_effective_entry_module(command,
                                                       &outPrepared->project,
                                                       normalizedEntryModule,
                                                       sizeof(normalizedEntryModule),
                                                       &effectiveEntryModule,
                                                       &entryIdentifier)) {
        ZrCore_Log_Error(state, "failed to resolve project entry target\n");
        ZrCli_Runtime_PreparedProject_Free(outPrepared);
        return ZR_FALSE;
    }
    zr_cli_runtime_trace("effective entry='%s' executionMode=%d debug=%d",
                         effectiveEntryModule != ZR_NULL ? effectiveEntryModule : "<null>",
                         (int)command->executionMode,
                         (int)command->debugEnabled);

    if (command->executionMode == ZR_CLI_EXECUTION_MODE_INTERP) {
        outPrepared->global->sourceLoader = zr_cli_runtime_source_first_loader;
    } else if (command->executionMode == ZR_CLI_EXECUTION_MODE_BINARY) {
        outPrepared->global->sourceLoader = zr_cli_runtime_binary_first_loader;
    }

    if (!ZrCli_Runtime_InjectProcessArguments(state,
                                              entryIdentifier,
                                              command->programArgs,
                                              command->programArgCount)) {
        ZrCore_Log_Error(state, "failed to initialize zr.system.process.arguments\n");
        ZrCli_Runtime_PreparedProject_Free(outPrepared);
        return ZR_FALSE;
    }
    zr_cli_runtime_trace("process arguments injected");
    snprintf(outPrepared->effectiveEntryModule,
             sizeof(outPrepared->effectiveEntryModule),
             "%s",
             effectiveEntryModule != ZR_NULL ? effectiveEntryModule : "");
    outPrepared->global->scriptEntryKey = outPrepared->effectiveEntryModule;
    snprintf(outPrepared->entryIdentifier,
             sizeof(outPrepared->entryIdentifier),
             "%s",
             entryIdentifier != ZR_NULL ? entryIdentifier : command->projectPath);
    return ZR_TRUE;
}

TZrBool ZrCli_Runtime_PrepareProjectExecution(const SZrCliCommand *command,
                                              SZrCliPreparedProjectRuntime *outPrepared) {
    return ZrCli_Runtime_PrepareProjectExecutionWithBootstrap(command, outPrepared, ZR_NULL, ZR_NULL);
}

TZrBool ZrCli_Runtime_RunPreparedProjectCapture(SZrCliPreparedProjectRuntime *prepared,
                                                const SZrCliCommand *command,
                                                SZrCliRunCapture *outCapture) {
    SZrGlobalState *global;
    const SZrCliProjectContext *project;
    const TZrChar *effectiveEntryModule;
    SZrState *state;
    SZrFunction *entryFunction = ZR_NULL;
    SZrTypeValue result;
    TZrChar loadedEntryPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrBool success = ZR_FALSE;
    TZrBool loadedBinary = ZR_FALSE;
    const TZrChar *executedVia = ZR_NULL;
#if defined(ZR_VM_CLI_HAS_DEBUG_AGENT)
    ZrDebugProfile profile;
    TZrBool profileStarted = ZR_FALSE;
    ZrDebugCoverage coverage;
    TZrBool coverageStarted = ZR_FALSE;
#endif

    if (prepared == ZR_NULL || prepared->global == ZR_NULL || command == ZR_NULL || outCapture == ZR_NULL) {
        ZrCore_Log_Error(ZR_NULL, "prepared project runtime is incomplete\n");
        return ZR_FALSE;
    }

    zr_cli_runtime_reset_capture(outCapture);
    ZrCore_Value_ResetAsNull(&result);
    /* capture 成功前 VM 始终属于 prepared；任何执行/报告失败路径都由本函数释放它。 */
    global = prepared->global;
    project = &prepared->project;
    effectiveEntryModule = prepared->effectiveEntryModule;
    state = global->mainThreadState;

#if !defined(ZR_VM_CLI_HAS_DEBUG_AGENT)
    if (command->debugEnabled || command->profileEnabled || command->coverageEnabled) {
        ZrCore_Log_Error(state, "debug/profile/coverage support is not built into this CLI\n");
        ZrCli_Runtime_PreparedProject_Free(prepared);
        return ZR_FALSE;
    }
#else
    if (command->debugEnabled && command->profileEnabled) {
        ZrCore_Log_Error(state, "--profile cannot be combined with --debug\n");
        ZrCli_Runtime_PreparedProject_Free(prepared);
        return ZR_FALSE;
    }

    if (command->debugEnabled && command->coverageEnabled) {
        ZrCore_Log_Error(state, "--coverage cannot be combined with --debug\n");
        ZrCli_Runtime_PreparedProject_Free(prepared);
        return ZR_FALSE;
    }

    if (command->profileEnabled && command->coverageEnabled) {
        ZrCore_Log_Error(state, "--coverage cannot be combined with --profile\n");
        ZrCli_Runtime_PreparedProject_Free(prepared);
        return ZR_FALSE;
    }

    ZrDebug_Profile_Init(&profile);
    ZrDebug_Coverage_Init(&coverage);
    if (command->profileEnabled) {
        if (!ZrDebug_Profile_StartWithSampling(&profile, state, ZR_CLI_PROFILE_SAMPLE_PERIOD)) {
            ZrCore_Log_Error(state, "failed to start profiler\n");
            ZrDebug_Coverage_Destroy(&coverage);
            ZrCli_Runtime_PreparedProject_Free(prepared);
            return ZR_FALSE;
        }
        profileStarted = ZR_TRUE;
    }

    if (command->debugEnabled) {
        ZrDebugAgentConfig debugConfig;
        ZrDebugAgent *debugAgent = ZR_NULL;
        TZrChar debugError[256];
        TZrChar debugAuthToken[65];
        TZrBool ignoredFunction = ZR_FALSE;

        if (command->executionMode == ZR_CLI_EXECUTION_MODE_BINARY) {
            global->sourceLoader = zr_cli_runtime_binary_first_loader;
        }

        if (!zr_cli_runtime_load_entry_function(state,
                                                project,
                                                effectiveEntryModule,
                                                command->executionMode == ZR_CLI_EXECUTION_MODE_BINARY,
                                                &entryFunction,
                                                &loadedBinary,
                                                loadedEntryPath,
                                                sizeof(loadedEntryPath))) {
            ZrCore_Log_Error(state, "failed to load project entry: %s\n", effectiveEntryModule);
            zr_cli_runtime_stop_profile(&profile, &profileStarted);
            zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
            ZrCli_Runtime_PreparedProject_Free(prepared);
            return ZR_FALSE;
        }
        zr_cli_runtime_trace("debug entry loaded '%s'", loadedEntryPath);

        ignoredFunction = ZrCore_GarbageCollector_IgnoreObject(state, ZR_CAST_RAW_OBJECT_AS_SUPER(entryFunction));
        zr_cli_runtime_prepare_entry_module(state, entryFunction, loadedEntryPath);
        if (!zr_cli_runtime_dump_bytecode(state, command, entryFunction)) {
            if (ignoredFunction) {
                ZrCore_GarbageCollector_UnignoreObject(global, ZR_CAST_RAW_OBJECT_AS_SUPER(entryFunction));
            }
            ZrCore_Function_ReleaseHostRoot(state, entryFunction);
            zr_cli_runtime_stop_profile(&profile, &profileStarted);
            zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
            ZrCli_Runtime_PreparedProject_Free(prepared);
            return ZR_FALSE;
        }

        memset(&debugConfig, 0, sizeof(debugConfig));
        if (!ZrNetwork_GenerateDebugToken(debugAuthToken, sizeof(debugAuthToken))) {
            ZrCore_Log_Error(state, "failed to generate debug authentication token\n");
            if (ignoredFunction) {
                ZrCore_GarbageCollector_UnignoreObject(global, ZR_CAST_RAW_OBJECT_AS_SUPER(entryFunction));
            }
            zr_cli_runtime_stop_profile(&profile, &profileStarted);
            zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
            ZrCli_Runtime_PreparedProject_Free(prepared);
            return ZR_FALSE;
        }
        debugConfig.address = command->debugAddress;
        debugConfig.suspend_on_start = command->debugWait;
        debugConfig.wait_for_client = command->debugWait;
        debugConfig.auth_token = debugAuthToken;
        debugConfig.stop_on_uncaught_exception = ZR_TRUE;

        if (!ZrDebug_AgentStart(state,
                                entryFunction,
                                effectiveEntryModule,
                                &debugConfig,
                                &debugAgent,
                                debugError,
                                sizeof(debugError))) {
            ZrCore_Log_Error(state, "failed to start debug agent: %s\n", debugError);
            memset(debugAuthToken, 0, sizeof(debugAuthToken));
            if (ignoredFunction) {
                ZrCore_GarbageCollector_UnignoreObject(global, ZR_CAST_RAW_OBJECT_AS_SUPER(entryFunction));
            }
            ZrCore_Function_ReleaseHostRoot(state, entryFunction);
            zr_cli_runtime_stop_profile(&profile, &profileStarted);
            zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
            ZrCli_Runtime_PreparedProject_Free(prepared);
            return ZR_FALSE;
        }

        zr_cli_runtime_emit_debug_endpoint(state, command, debugAgent, debugAuthToken);
        success = zr_cli_runtime_execute_function(state, entryFunction, &result);
        if (!success) {
            ZrDebug_NotifyException(debugAgent);
        }
        ZrDebug_NotifyTerminated(debugAgent, success);
        ZrDebug_AgentStop(debugAgent);
        memset(debugAuthToken, 0, sizeof(debugAuthToken));
        if (ignoredFunction) {
            ZrCore_GarbageCollector_UnignoreObject(global, ZR_CAST_RAW_OBJECT_AS_SUPER(entryFunction));
        }
        ZrCore_Function_ReleaseHostRoot(state, entryFunction);
        executedVia = loadedBinary ? "binary" : "interp";

        if (!success) {
            zr_cli_runtime_handle_failure(state, state->threadStatus);
            zr_cli_runtime_stop_profile(&profile, &profileStarted);
            zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
            ZrCli_Runtime_PreparedProject_Free(prepared);
            return ZR_FALSE;
        }
    } else
#endif
    switch (command->executionMode) {
        case ZR_CLI_EXECUTION_MODE_INTERP: {
            if (command->mode == ZR_CLI_MODE_RUN_PROJECT_MODULE ||
                command->coverageEnabled ||
                command->dumpBytecodeEnabled) {
                if (!zr_cli_runtime_load_entry_function(state,
                                                        project,
                                                        effectiveEntryModule,
                                                        ZR_FALSE,
                                                        &entryFunction,
                                                        &loadedBinary,
                                                        loadedEntryPath,
                                                        sizeof(loadedEntryPath))) {
                    ZrCore_Log_Error(state, "failed to load project entry: %s\n", effectiveEntryModule);
                    zr_cli_runtime_stop_profile(&profile, &profileStarted);
                    zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
                    ZrCli_Runtime_PreparedProject_Free(prepared);
                    return ZR_FALSE;
                }

                zr_cli_runtime_trace("interp module entry loaded '%s'", loadedEntryPath);
                if (!zr_cli_runtime_dump_bytecode(state, command, entryFunction)) {
                    zr_cli_runtime_stop_profile(&profile, &profileStarted);
                    zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
                    ZrCli_Runtime_PreparedProject_Free(prepared);
                    return ZR_FALSE;
                }
                if (!zr_cli_runtime_start_coverage(state, command, &coverage, &coverageStarted, entryFunction)) {
                    zr_cli_runtime_stop_profile(&profile, &profileStarted);
                    zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
                    ZrCli_Runtime_PreparedProject_Free(prepared);
                    return ZR_FALSE;
                }
                success = zr_cli_runtime_prepare_and_execute_entry(state, entryFunction, loadedEntryPath, &result);
            } else {
                zr_cli_runtime_trace("run project via library");
                EZrThreadStatus status = ZrLibrary_Project_Run(state, &result);
                success = status == ZR_THREAD_STATUS_FINE;
            }
            executedVia = "interp";
        } break;

        case ZR_CLI_EXECUTION_MODE_BINARY:
            if (!zr_cli_runtime_load_entry_function(state, project, effectiveEntryModule, ZR_TRUE, &entryFunction, &loadedBinary, loadedEntryPath,
                                                    sizeof(loadedEntryPath))) {
                ZrCore_Log_Error(state, "failed to load project entry: %s\n", effectiveEntryModule);
                zr_cli_runtime_stop_profile(&profile, &profileStarted);
                zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
                ZrCli_Runtime_PreparedProject_Free(prepared);
                return ZR_FALSE;
            }

            zr_cli_runtime_trace("binary entry loaded '%s'", loadedEntryPath);
            if (!zr_cli_runtime_dump_bytecode(state, command, entryFunction)) {
                zr_cli_runtime_stop_profile(&profile, &profileStarted);
                zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
                ZrCli_Runtime_PreparedProject_Free(prepared);
                return ZR_FALSE;
            }
            if (!zr_cli_runtime_start_coverage(state, command, &coverage, &coverageStarted, entryFunction)) {
                zr_cli_runtime_stop_profile(&profile, &profileStarted);
                zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
                ZrCli_Runtime_PreparedProject_Free(prepared);
                return ZR_FALSE;
            }
            success = zr_cli_runtime_prepare_and_execute_entry(state, entryFunction, loadedEntryPath, &result);
            executedVia = loadedBinary ? "binary" : "interp";
            break;

        default:
            ZrCore_Log_Error(state, "unknown execution mode: %d\n", (int)command->executionMode);
            zr_cli_runtime_stop_profile(&profile, &profileStarted);
            zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
            ZrCli_Runtime_PreparedProject_Free(prepared);
            return ZR_FALSE;
    }

    if (!success) {
        zr_cli_runtime_handle_failure(state, state->threadStatus);
        zr_cli_runtime_stop_profile(&profile, &profileStarted);
        zr_cli_runtime_stop_coverage(&coverage, &coverageStarted);
        ZrCli_Runtime_PreparedProject_Free(prepared);
        return ZR_FALSE;
    }

#if defined(ZR_VM_CLI_HAS_DEBUG_AGENT)
    if (profileStarted) {
        ZrDebug_Profile_Stop(&profile);
        profileStarted = ZR_FALSE;
        if (!zr_cli_runtime_write_profile_report(state, command, &profile)) {
            ZrDebug_Profile_Destroy(&profile);
            ZrDebug_Coverage_Destroy(&coverage);
            ZrCli_Runtime_PreparedProject_Free(prepared);
            return ZR_FALSE;
        }
        ZrDebug_Profile_Destroy(&profile);
    }
    if (coverageStarted) {
        ZrDebug_Coverage_Stop(&coverage);
        coverageStarted = ZR_FALSE;
        if (!zr_cli_runtime_write_coverage_report(state, command, &coverage)) {
            ZrDebug_Coverage_Destroy(&coverage);
            ZrCli_Runtime_PreparedProject_Free(prepared);
            return ZR_FALSE;
        }
        ZrDebug_Coverage_Destroy(&coverage);
    } else {
        ZrDebug_Coverage_Destroy(&coverage);
    }
#endif

    if (!zr_cli_runtime_write_heap_summary_report(state, command, ZR_FALSE, ZR_TRUE)) {
        ZrCli_Runtime_PreparedProject_Free(prepared);
        return ZR_FALSE;
    }

    /* 仅在所有附加报告完成后转移 VM；result 中的 GC 对象依赖此 global 的有效期。 */
    if (command->jitStats) {
#if ZR_CLI_HAS_JIT
        SZrJitStats stats;
        if (ZrJit_Stats(prepared->global, &stats)) {
            fprintf(stderr, "jit mode=%s tier0_calls=%" PRIu64 " tier1_calls=%" PRIu64
                    " tier0_published=%" PRIu64 " tier1_published=%" PRIu64
                    " tier0_compile_us=%" PRIu64 " tier1_compile_us=%" PRIu64 " promotion_us=%" PRIu64
                    " fallback=%" PRIu64 " rejected=%" PRIu64 " failed=%" PRIu64 " guard_exits=%" PRIu64
                    " polls=%" PRIu64 " branches=%" PRIu64 " backedges=%" PRIu64
                    " native_instructions=%" PRIu64 " code_bytes=%" PRIu64
                    " interpreted_instructions=%" PRIu64 " native_coverage=%.3f tier0_instructions=%" PRIu64
                    " tier1_instructions=%" PRIu64 " osr_entries=%" PRIu64 " native_resumes=%" PRIu64
                    " field_hits=%" PRIu64 " field_misses=%" PRIu64 " call_resumes=%" PRIu64
                    " queue_wait_us=%" PRIu64 " cache_evictions=%" PRIu64 " fallback_pending=%" PRIu64
                    " fallback_unsupported=%" PRIu64 "\n",
                    command->jitMode == 1 ? "quick" : "tiered", stats.calls[0], stats.calls[1],
                    stats.published[0], stats.published[1], stats.compileMicros[0], stats.compileMicros[1],
                    stats.promotionMicros, stats.fallbacks, stats.rejected, stats.failures, stats.guardExits,
                    stats.polls, stats.branches, stats.backedges, stats.nativeInstructions, stats.codeBytes,
                    stats.interpretedInstructions, stats.nativeInstructions ? 100.0 * stats.nativeInstructions /
                    ((double)stats.nativeInstructions + stats.interpretedInstructions) : 0.0,
                    stats.tierInstructions[0], stats.tierInstructions[1], stats.osrEntries, stats.nativeResumes,
                    stats.fieldHits, stats.fieldMisses, stats.callResumes, stats.queueWaitMicros, stats.cacheEvictions,
                    stats.pending, stats.unsupported);
        } else
#endif
            fprintf(stderr, "jit mode=off tier0_calls=0 tier1_calls=0\n");
    }
    prepared->global->scriptEntryKey = NULL;
    outCapture->global = prepared->global;
    outCapture->result = result;
    snprintf(outCapture->executedVia,
             sizeof(outCapture->executedVia),
             "%s",
             executedVia != ZR_NULL ? executedVia : zr_cli_runtime_mode_name(command->executionMode));
    prepared->global = ZR_NULL;
    return ZR_TRUE;
}

static TZrBool zr_cli_runtime_run_project_capture_internal(const SZrCliCommand *command, SZrCliRunCapture *outCapture) {
    SZrCliPreparedProjectRuntime prepared;

    if (outCapture == ZR_NULL || command == ZR_NULL || command->projectPath == ZR_NULL) {
        ZrCore_Log_Error(ZR_NULL, "run mode requires a project path\n");
        return ZR_FALSE;
    }

    if (!ZrCli_Runtime_PrepareProjectExecution(command, &prepared)) {
        return ZR_FALSE;
    }

    return ZrCli_Runtime_RunPreparedProjectCapture(&prepared, command, outCapture);
}

int ZrCli_Runtime_RunInline(const SZrCliCommand *command) {
    SZrGlobalState *global;
    SZrState *state;
    SZrString *sourceName;
    SZrFunction *entryFunction;
    SZrTypeValue result;
    const TZrChar *sourceLabel;
    TZrBool success;

    if (command == ZR_NULL || command->inlineCode == ZR_NULL) {
        ZrCore_Log_Error(ZR_NULL, "inline mode requires source code\n");
        return 1;
    }

    global = ZrCli_Project_CreateBareGlobal();
    if (global == ZR_NULL) {
        ZrCore_Log_Error(ZR_NULL, "failed to initialize inline runtime\n");
        return 1;
    }

    if (!ZrCli_Project_RegisterStandardModules(global)) {
        ZrCore_Log_Error(global->mainThreadState, "failed to register standard modules\n");
        ZrLibrary_NativeRegistry_Free(global);
        ZrCore_GlobalState_Free(global);
        return 1;
    }

    state = global->mainThreadState;
    sourceLabel = command->inlineModeAlias != ZR_NULL ? command->inlineModeAlias : "<inline>";
    if (!ZrCli_Runtime_InjectProcessArguments(state,
                                              sourceLabel,
                                              command->programArgs,
                                              command->programArgCount)) {
        ZrCore_Log_Error(state, "failed to initialize zr.system.process.arguments\n");
        ZrLibrary_NativeRegistry_Free(global);
        ZrCore_GlobalState_Free(global);
        return 1;
    }

    sourceName = ZrCore_String_CreateFromNative(state, sourceLabel);
    entryFunction = ZrParser_Source_Compile(state, command->inlineCode, strlen(command->inlineCode), sourceName);
    if (entryFunction == ZR_NULL) {
        ZrLibrary_NativeRegistry_Free(global);
        ZrCore_GlobalState_Free(global);
        return 1;
    }

    success = zr_cli_runtime_prepare_and_execute_entry(state, entryFunction, sourceLabel, &result);
    if (!success) {
        zr_cli_runtime_handle_failure(state, state->threadStatus);
        ZrLibrary_NativeRegistry_Free(global);
        ZrCore_GlobalState_Free(global);
        return 1;
    }

    if (!zr_cli_runtime_print_result(state, &result)) {
        ZrLibrary_NativeRegistry_Free(global);
        ZrCore_GlobalState_Free(global);
        return 1;
    }

    ZrLibrary_NativeRegistry_Free(global);
    ZrCore_GlobalState_Free(global);
    return 0;
}

int ZrCli_Runtime_RunProject(const SZrCliCommand *command) {
    SZrCliRunCapture capture;
    SZrState *state;

    if (!ZrCli_Runtime_RunProjectCapture(command, &capture)) {
        return 1;
    }

    state = capture.global != ZR_NULL ? capture.global->mainThreadState : ZR_NULL;
    int exitCode = capture.global->scriptMainReturned ? capture.global->scriptMainExitCode : 0;
    if (!capture.global->scriptMainReturned && !zr_cli_runtime_print_result(state, &capture.result)) {
        ZrCli_Runtime_RunCapture_Free(&capture);
        return 1;
    }

    zr_cli_runtime_emit_executed_via(state,
                                     command,
                                     capture.executedVia[0] != '\0'
                                             ? capture.executedVia
                                             : zr_cli_runtime_mode_name(command->executionMode));
    if (!zr_cli_runtime_write_heap_summary_report(state, command, ZR_TRUE, ZR_FALSE)) {
        ZrCli_Runtime_RunCapture_Free(&capture);
        return 1;
    }
    ZrCli_Runtime_RunCapture_Free(&capture);
    return exitCode;
}

TZrBool ZrCli_Runtime_RunProjectCapture(const SZrCliCommand *command, SZrCliRunCapture *outCapture) {
    return zr_cli_runtime_run_project_capture_internal(command, outCapture);
}
