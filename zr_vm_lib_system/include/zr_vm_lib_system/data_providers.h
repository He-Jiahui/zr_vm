#ifndef ZR_SYSTEM_DATA_PROVIDERS_H
#define ZR_SYSTEM_DATA_PROVIDERS_H
#include "zr_vm_lib_system/conf.h"
#include "zr_vm_library/native_binding.h"
ZR_VM_LIB_SYSTEM_API const ZrLibModuleDescriptor *ZrSystem_Clock_GetModule(void);
ZR_VM_LIB_SYSTEM_API const ZrLibModuleDescriptor *ZrSystem_Random_GetModule(void);
ZR_VM_LIB_SYSTEM_API const ZrLibModuleDescriptor *ZrSystem_Encoding_GetModule(void);
ZR_VM_LIB_SYSTEM_API const ZrLibModuleDescriptor *ZrSystem_Json_GetModule(void);
#endif
