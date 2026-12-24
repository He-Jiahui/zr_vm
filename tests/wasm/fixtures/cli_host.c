/* Stands in for an engine's modules: scripts are compiled against this declaration. */
#include "zr_vm_library/native_binding.h"
#include "zr_vm_library/native_registry.h"

TZrBool ZrCli_RegisterHostModules(SZrGlobalState *global);

static TZrBool scale(ZrLibCallContext *context, SZrTypeValue *result) {
    TZrInt64 points = 0;
    if (!ZrLib_CallContext_ReadInt(context, 0, &points)) return ZR_FALSE;
    ZrLib_Value_SetInt(context->state, result, points * 10);
    return ZR_TRUE;
}

static const ZrLibParameterDescriptor scale_parameters[] = {{.name = "points", .typeName = "int"}};
static const ZrLibFunctionDescriptor functions[] = {{.name = "scale",
                                                     .minArgumentCount = 1,
                                                     .maxArgumentCount = 1,
                                                     .callback = scale,
                                                     .returnTypeName = "int",
                                                     .parameters = scale_parameters,
                                                     .parameterCount = 1}};
static const ZrLibModuleDescriptor host_demo = {.abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION,
                                                .moduleName = "host_demo",
                                                .functions = functions,
                                                .functionCount = 1,
                                                .moduleVersion = "1.0.0",
                                                .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION,
                                                .publicContractHash = "host_demo:v1"};

TZrBool ZrCli_RegisterHostModules(SZrGlobalState *global) {
    return ZrLibrary_NativeRegistry_RegisterModule(global, &host_demo);
}
