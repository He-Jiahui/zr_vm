/* Runs one project through the interpreter or through its compiled modules, and
 * times only the program itself. Compilation and linking happen before, outside. */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "zr_vm_core/exception.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/task_runtime.h"
#include "zr_vm_core/value.h"
#include "zr_vm_lib_container/module.h"
#include "zr_vm_lib_math/module.h"
#include "zr_vm_lib_system/module.h"
#include "zr_vm_library/aot_runtime.h"
#include "zr_vm_library/common_state.h"
#include "zr_vm_library/project.h"
#include "zr_vm_parser.h"

static double now_ms(void) {
    struct timespec now;
    if (timespec_get(&now, TIME_UTC) != TIME_UTC) return 0.0;
    return (double)now.tv_sec * 1e3 + (double)now.tv_nsec / 1e6;
}

static void report_failure(SZrState *state, const char *mode) {
    const char *error = ZrLibrary_AotRuntime_GetLastError(state->global);
    if (state->hasCurrentException) ZrCore_Exception_LogUnhandled(state, &state->currentException);
    fprintf(stderr, "%s run failed: %s\n", mode, error != ZR_NULL ? error : "no AOT diagnostic");
}

int main(int argc, char **argv) {
    SZrGlobalState *global;
    SZrState *state;
    SZrString *text;
    SZrTypeValue result;
    EZrLibraryProjectExecutionMode executionMode = ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_NATIVE;
    EZrAotBackendKind backend = ZR_AOT_BACKEND_KIND_NATIVE;
    TZrBool compiled, success;
    double started, elapsed;
    const char *executedVia = "interp";

    if (argc != 3 || (strcmp(argv[1], "interp") != 0 && strcmp(argv[1], "aot_native") != 0 &&
                      strcmp(argv[1], "aot_llvm") != 0)) {
        fprintf(stderr, "usage: %s interp|aot_native|aot_llvm PROJECT.zrp\n", argv[0]);
        return 2;
    }
    compiled = (TZrBool)(strcmp(argv[1], "interp") != 0);
    if (strcmp(argv[1], "aot_llvm") == 0) {
        executionMode = ZR_LIBRARY_PROJECT_EXECUTION_MODE_AOT_LLVM;
        backend = ZR_AOT_BACKEND_KIND_LLVM;
    }
    global = ZrLibrary_CommonState_CommonGlobalState_New((TZrNativeString)argv[2]);
    if (global == ZR_NULL) {
        fprintf(stderr, "cannot load project %s\n", argv[2]);
        return 1;
    }
    state = global->mainThreadState;
    global->scriptPreludeEnabled = ZR_TRUE;
    ZrParser_ToGlobalState_Register(state);
    if (!ZrVmLibMath_Register(global) || !ZrVmLibSystem_Register(global) || !ZrVmLibContainer_Register(global) ||
        !ZrCore_TaskRuntime_RegisterBuiltins(global) ||
        (compiled && !ZrLibrary_AotRuntime_ConfigureGlobal(global, executionMode, ZR_TRUE))) {
        fprintf(stderr, "cannot prepare the runtime\n");
        ZrLibrary_CommonState_CommonGlobalState_Free(global);
        return 1;
    }

    ZrCore_Value_ResetAsNull(&result);
    started = now_ms();
    success = compiled ? ZrLibrary_AotRuntime_ExecuteEntry(state, backend, &result)
                       : (TZrBool)(ZrLibrary_Project_Run(state, &result) == ZR_THREAD_STATUS_FINE);
    elapsed = now_ms() - started;
    if (!success) {
        report_failure(state, argv[1]);
        ZrLibrary_CommonState_CommonGlobalState_Free(global);
        return 1;
    }
    if (compiled) executedVia = ZrLibrary_AotRuntime_ExecutedViaName(ZrLibrary_AotRuntime_GetExecutedVia(global));
    text = ZrCore_Value_ConvertToString(state, &result);
    printf("result=%s\nexecuted_via=%s\nrun_ms=%.3f\n", text != ZR_NULL ? ZrCore_String_GetNativeString(text) : "?",
           executedVia, elapsed);
    ZrLibrary_CommonState_CommonGlobalState_Free(global);
    return 0;
}
