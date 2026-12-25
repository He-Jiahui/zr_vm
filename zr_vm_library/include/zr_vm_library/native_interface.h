//
// Interface descriptions of registered native modules, for tools outside the host process.
//

#ifndef ZR_VM_LIBRARY_NATIVE_INTERFACE_H
#define ZR_VM_LIBRARY_NATIVE_INTERFACE_H

#include "zr_vm_library/native_registry.h"

/* Additive optional fields keep this version. Readers ignore unknown fields. */
#define ZR_LIBRARY_NATIVE_INTERFACE_SCHEMA_VERSION 1
/* A larger description is refused, because no reader accepts it. */
#define ZR_LIBRARY_NATIVE_INTERFACE_MAX_BYTES (8U * 1024U * 1024U)

/**
 * @brief Describe the given modules as schema_version 1 JSON.
 *
 * The text names types, members and documentation. It contains no callback, address or host path.
 * @return Text owned by the caller, released with FreeText. NULL if a module or member has no name, if two
 * modules share a name, if the text is too large, or if memory runs out. Nothing partial is returned.
 */
ZR_LIBRARY_API TZrChar *ZrLibrary_NativeInterface_SerializeModules(const ZrLibModuleDescriptor *const *modules,
                                                                   TZrSize moduleCount);
/**
 * @brief Describe every module the host registered with this VM. Official zr.* modules are omitted, because
 * each tool has its own copy of them.
 * @note Call on the thread that owns the VM: descriptors are borrowed from the registry.
 */
ZR_LIBRARY_API TZrChar *ZrLibrary_NativeInterface_SerializeRegistry(SZrGlobalState *global);
ZR_LIBRARY_API void ZrLibrary_NativeInterface_FreeText(TZrChar *text);
/**
 * @brief Publish a description at path. Missing parent directories are created.
 * @note The file is replaced in one step, so a reader sees the old text or the new text. On failure the
 * old file stays in place.
 */
ZR_LIBRARY_API TZrBool ZrLibrary_NativeInterface_WriteFile(const TZrChar *path, const TZrChar *text);

#endif // ZR_VM_LIBRARY_NATIVE_INTERFACE_H
