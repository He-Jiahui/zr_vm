/* Stands in for an engine's C layer: it uses the VM's own API, not only the exported functions. */
#include <stdint.h>

#include "zr_vm_core/global.h"
#include "zr_vm_library/common_state.h"
#include "zr_vm_library/native_registry.h"
#include "zr_vm_lib_system/exception_registry.h"

/* Opens and closes a VM. Returns the entity, so the test also covers 64-bit arguments. */
int64_t zr_wasm_embedding_probe(int64_t entity) {
    SZrCallbackGlobal callbacks = {0};
    SZrGlobalState *vm = ZrCore_GlobalState_New(ZrLibrary_CommonState_BuiltinAllocator, ZR_NULL, 0, &callbacks);
    TZrBool ready;

    if (vm == ZR_NULL) {
        return -1;
    }
    ZrCore_GlobalState_InitRegistry(vm->mainThreadState, vm);
    ready = ZrLibrary_NativeRegistry_RegisterModule(vm, ZrSystem_ExceptionRegistry_GetModule());
    ZrLibrary_NativeRegistry_Free(vm);
    ZrCore_GlobalState_Free(vm);
    return ready ? entity : -2;
}
