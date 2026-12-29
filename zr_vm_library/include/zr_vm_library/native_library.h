#ifndef ZR_VM_LIBRARY_NATIVE_LIBRARY_H
#define ZR_VM_LIBRARY_NATIVE_LIBRARY_H

#include "zr_vm_library/project.h"

typedef enum EZrLibrary_NativeKind {
    ZR_LIBRARY_NATIVE_FFI,
    ZR_LIBRARY_NATIVE_PLUGIN
} EZrLibrary_NativeKind;

typedef enum EZrLibrary_NativeSource {
    ZR_LIBRARY_NATIVE_UNMAPPED,
    ZR_LIBRARY_NATIVE_FILE,
    ZR_LIBRARY_NATIVE_SYSTEM,
    ZR_LIBRARY_NATIVE_INVALID
} EZrLibrary_NativeSource;

/* Only UNMAPPED permits legacy discovery. FILE and SYSTEM fill path without opening the library. */
ZR_LIBRARY_API EZrLibrary_NativeSource ZrLibrary_Project_ResolveNativeLibrary(
        const SZrLibrary_Project *project, EZrLibrary_NativeKind kind, const char *name,
        char *path, TZrSize capacity);

/* The caller owns one platform loader reference on success. */
ZR_LIBRARY_API void *ZrLibrary_NativeLibrary_Open(const char *path, EZrLibrary_NativeSource source,
                                                 char *error, TZrSize errorSize);
ZR_LIBRARY_API void *ZrLibrary_NativeLibrary_FindSymbol(void *handle, const char *name);
ZR_LIBRARY_API void ZrLibrary_NativeLibrary_Close(void *handle);

#endif
