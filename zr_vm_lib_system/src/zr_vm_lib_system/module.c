//
// Built-in zr.system native module registration.
//

#include "zr_vm_lib_system/module.h"
#include "zr_vm_lib_system/text_provider.h"
#include "zr_vm_lib_system/data_providers.h"

#include "zr_vm_lib_system/assembly_registry.h"
#include "zr_vm_lib_system/console_registry.h"
#include "zr_vm_lib_system/env_registry.h"
#include "zr_vm_lib_system/exception_registry.h"
#include "zr_vm_lib_system/fs_registry.h"
#include "zr_vm_lib_system/gc_registry.h"
#include "zr_vm_lib_system/process_registry.h"
#include "zr_vm_lib_system/vm_registry.h"

#include "zr_vm_core/module.h"

#ifndef ZR_ARRAY_COUNT
#define ZR_ARRAY_COUNT(value) (sizeof(value) / sizeof((value)[0]))
#endif

static const TZrChar g_system_root_type_hints_json[] =
        "{\n"
        "  \"schema\": \"zr.native.hints/v1\",\n"
        "  \"module\": \"zr.system\"\n"
        "}\n";

/* 聚合入口只发布叶模块链接；编译器与运行期据此解析 zr.system.<leaf>。 */
static const ZrLibModuleLinkDescriptor g_system_module_links[] = {
        {"console", "zr.system.console", "Console output helpers."},
        {"fs", "zr.system.fs", "Filesystem helpers."},
        {"assembly", "zr.system.assembly", "Current .zrm assembly resource helpers."},
        {"env", "zr.system.env", "Environment helpers."},
        {"process", "zr.system.process", "Process helpers."},
        {"gc", "zr.system.gc", "Garbage-collection controls."},
        {"exception", "zr.system.exception", "Exception hierarchy and global unhandled hooks."},
        {"vm", "zr.system.vm", "VM inspection and module invocation helpers."},
};

static const ZrLibModuleDescriptor g_system_root_module_descriptor = {
        ZR_VM_NATIVE_PLUGIN_ABI_VERSION,
        "zr.system",
        ZR_NULL,
        0,
        ZR_NULL,
        0,
        ZR_NULL,
        0,
        ZR_NULL,
        0,
        g_system_root_type_hints_json,
        "System native module root that aggregates leaf submodules.",
        g_system_module_links,
        ZR_ARRAY_COUNT(g_system_module_links),
        "1.0.0",
        ZR_VM_NATIVE_RUNTIME_ABI_VERSION,
        0,
        ZR_NULL,
};

const ZrLibModuleDescriptor *ZrVmLibSystem_GetModuleDescriptor(void) {
    return &g_system_root_module_descriptor;
}

/* 注册后立即物化 Error 原型，供运行期异常包装和派生类型判断使用。 */
static TZrBool system_materialize_exception_module(SZrGlobalState *global) {
    SZrString *moduleName;

    if (global == ZR_NULL || global->mainThreadState == ZR_NULL) {
        return ZR_FALSE;
    }

    moduleName = ZrCore_String_CreateFromNative(
            global->mainThreadState, "zr.system.exception");
    return moduleName != ZR_NULL &&
           ZrCore_Module_ImportByPath(global->mainThreadState, moduleName) !=
                   ZR_NULL;
}

TZrBool ZrVmLibSystem_Register(SZrGlobalState *global) {
    const ZrLibModuleDescriptor *leafModules[] = {
            ZrSystem_Clock_GetModule(),
            ZrSystem_Random_GetModule(),
            ZrSystem_Encoding_GetModule(),
            ZrSystem_Json_GetModule(),
            ZrSystem_Text_GetModule(),
            ZrSystem_ConsoleRegistry_GetModule(),
            ZrSystem_FsRegistry_GetModule(),
            ZrSystem_AssemblyRegistry_GetModule(),
            ZrSystem_EnvRegistry_GetModule(),
            ZrSystem_ProcessRegistry_GetModule(),
            ZrSystem_GcRegistry_GetModule(),
            ZrSystem_ExceptionRegistry_GetModule(),
            ZrSystem_VmRegistry_GetModule(),
    };
    TZrSize index;

    if (global == ZR_NULL) {
        return ZR_FALSE;
    }

    /* 先登记叶模块，再登记带链接的根模块；最后导入 exception 使原型可用。 */
    for (index = 0; index < ZR_ARRAY_COUNT(leafModules); index++) {
        if (leafModules[index] == ZR_NULL ||
            !ZrLibrary_NativeRegistry_RegisterModule(global, leafModules[index])) {
            return ZR_FALSE;
        }
    }

    if (!ZrLibrary_NativeRegistry_RegisterModule(
                global, &g_system_root_module_descriptor)) {
        return ZR_FALSE;
    }

    return system_materialize_exception_module(global);
}

#if defined(ZR_LIBRARY_TYPE_SHARED)
const ZrLibModuleDescriptor *ZrVm_GetNativeModule_v1(void) {
    return &g_system_root_module_descriptor;
}
#endif
