#ifndef ZR_VM_LIBRARY_NATIVE_BINDING_CALL_BINDING_H
#define ZR_VM_LIBRARY_NATIVE_BINDING_CALL_BINDING_H

#include "zr_vm_library/native_binding.h"
#include "zr_vm_core/call_binding.h"

/** @brief 将函数、方法和元方法描述符投影为同一编译期调用绑定契约。 */
typedef enum EZrNativeCallBindingDescriptorKind {
    ZR_NATIVE_CALL_BINDING_FUNCTION = 0,
    ZR_NATIVE_CALL_BINDING_METHOD = 1,
    ZR_NATIVE_CALL_BINDING_META_METHOD = 2
} EZrNativeCallBindingDescriptorKind;

/** @brief 为指定原生描述符建立稳定的调用契约，供编译器和运行时验证身份。
 * @pre descriptor 必须与 kind 匹配，module/type 在调用期间保持有效。
 */
ZR_LIBRARY_API TZrBool ZrLibrary_NativeCallBinding_GetDescriptorContract(
        const ZrLibModuleDescriptor *module,
        const ZrLibTypeDescriptor *type,
        EZrNativeCallBindingDescriptorKind kind,
        const void *descriptor,
        SZrCallBindingContract *outContract);

/** @brief Hashes of the module and type that a pass over descriptors saw last. Start with zeroes. */
typedef struct SZrNativeContractHashCache {
    const ZrLibModuleDescriptor *module;
    TZrUInt64 moduleHash;
    const ZrLibTypeDescriptor *type;
    TZrUInt64 typeHash;
} SZrNativeContractHashCache;

/** @brief The same contract for a pass over many descriptors of a module, which hashes the module only once.
 * @pre The descriptors do not change between calls that share a cache. cache may be null.
 */
ZR_LIBRARY_API TZrBool ZrLibrary_NativeCallBinding_GetDescriptorContractCached(
        const ZrLibModuleDescriptor *module,
        const ZrLibTypeDescriptor *type,
        EZrNativeCallBindingDescriptorKind kind,
        const void *descriptor,
        SZrNativeContractHashCache *cache,
        SZrCallBindingContract *outContract);

#endif
