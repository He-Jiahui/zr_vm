#include "zr_vm_library/native_binding.h"

/* Keep each shared image independent of symbols exported by the test executable. */
static TZrBool answer(ZrLibCallContext *context, SZrTypeValue *result) {
    if (!context || !result) return ZR_FALSE;
    *result = (SZrTypeValue){.type = ZR_VALUE_TYPE_INT64, .isNative = ZR_TRUE};
    result->value.nativeObject.nativeInt64 = SCOPE_ANSWER;
    return ZR_TRUE;
}

static const ZrLibFunctionDescriptor function = {
    .name = "answer", .callback = answer, .returnTypeName = "int"
};

const ZrLibModuleDescriptor *ZrVm_GetNativeModule_v1(void);
const ZrLibModuleDescriptor *ZrVm_GetNativeModule_v1(void) {
    static const ZrLibModuleDescriptor module = {
        .abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION, .moduleName = SCOPE_MODULE,
        .functions = &function, .functionCount = 1, .moduleVersion = "1.0.0",
        .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION
    };
    return &module;
}
