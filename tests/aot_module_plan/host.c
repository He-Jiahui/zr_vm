#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zr_vm_library/aot_runtime.h"
#include "zr_vm_library/common_state.h"
#include "zr_vm_library/native_binding.h"

/* Independent executable: no compiler, no preloads, no prior VM state. */
int main(int argc, char **argv) {
    if (argc < 6 || (argc - 3) % 3 != 0) return 2;
    size_t count = (size_t)(argc - 3) / 3;
    SZrModulePlanEntry *entries = calloc(count, sizeof(*entries));
    if (!entries) return 3;
    for (size_t i = 0; i < count; ++i) {
        entries[i].moduleKey = argv[3 + 3*i];
        entries[i].placement = (EZrModulePlacement)atoi(argv[4 + 3*i]);
        entries[i].zroHash = argv[5 + 3*i];
    }
    char error[256];
    SZrGlobalState *g = ZrLibrary_AotRuntime_NewPlannedGlobal(argv[1], entries, count, error, sizeof(error));
    free(entries);
    if (!g) { printf("plan rejected: %s\n", error); return 4; }
    int success = 1;
    for (size_t i = 0; i < count; ++i) {
        EZrModulePlacement required; EZrLibraryExecutedVia via;
        if (!ZrLibrary_AotRuntime_ModulePlacement(g, argv[3 + 3*i], &required, &via) || via != ZR_LIBRARY_EXECUTED_VIA_NONE) success = 0;
    }
    if (ZrLibrary_AotRuntime_ConfigureGlobal(g, ZR_LIBRARY_PROJECT_EXECUTION_MODE_INTERP, ZR_FALSE)) success = 0;
    for (int i = 0; i < 2 && success; ++i) {
        SZrTypeValue value = {0};
        if (!ZrLib_CallModuleExport(g->mainThreadState, "root", "answer", NULL, 0, &value) || !ZR_VALUE_IS_TYPE_SIGNED_INT(value.type)) {
            const char *why = ZrLibrary_AotRuntime_GetLastError(g);
            printf("call failed: %s\n", why ? why : "no AOT diagnostic"); success = 0; break;
        }
        printf("result %lld\n", (long long)value.value.nativeObject.nativeInt64);
        success = value.value.nativeObject.nativeInt64 == atoi(argv[2]) + i*4;
    }
    for (size_t i = 0; i < count; ++i) {
        EZrModulePlacement required; EZrLibraryExecutedVia via;
        if (!ZrLibrary_AotRuntime_ModulePlacement(g, argv[3 + 3*i], &required, &via)) return 5;
        printf("row %s %d %d\n", argv[3 + 3*i], (int)required, (int)via);
    }
    ZrLibrary_CommonState_CommonGlobalState_Free(g);
    return success ? 0 : 1;
}
